#include <patina/bake.hpp>

#include "bake_inputs.hpp"
#include "flow.hpp"
#include "generators.hpp"
#ifdef PATINA_WEBGL2
#include "gl/gl_bake.hpp"
#endif
#include "material_impl.hpp"
#include "plan.hpp"
#include "bands.hpp"
#include "shared_shaders.hpp"
#include "surface.hpp"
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

namespace {

// Fills the texels no face covers from their neighbours, coarser and coarser
// (push-pull), so mip levels and filtering never pull in black.
// (`halves`: the image itself, read as the halves the graphics card keeps it in.)
void Fill(std::vector<std::array<float, 4>>& img, const std::vector<uint8_t>& valid, uint32_t w, uint32_t h, bool halves = true) {
    if (w <= 1 && h <= 1)
        return;
    const uint32_t cw = std::max(1u, (w + 1) / 2), ch = std::max(1u, (h + 1) / 2);
    std::vector<std::array<float, 4>> coarse(size_t(cw) * ch, {0, 0, 0, 0});
    std::vector<uint8_t> cvalid(size_t(cw) * ch, 0);
    const size_t rowsAtOnce = 65536 / w + 1;   // (small ones: on this thread)
    ParallelBlocks(ch, rowsAtOnce, [&](size_t from, size_t to) {
    for (uint32_t y = static_cast<uint32_t>(from); y < to; ++y)
        for (uint32_t x = 0; x < cw; ++x) {
            std::array<float, 4> sum{0, 0, 0, 0};
            int n = 0;
            for (uint32_t dy = 0; dy < 2; ++dy)
                for (uint32_t dx = 0; dx < 2; ++dx) {
                    const uint32_t sx = x * 2 + dx, sy = y * 2 + dy;
                    if (sx >= w || sy >= h || !valid[size_t(sy) * w + sx])
                        continue;
                    for (int k = 0; k < 4; ++k)
                        sum[k] += halves ? shared::ToHalf(img[size_t(sy) * w + sx][k]) : img[size_t(sy) * w + sx][k];
                    ++n;
                }
            if (n) {
                for (int k = 0; k < 4; ++k)
                    coarse[size_t(y) * cw + x][k] = sum[k] / n;
                cvalid[size_t(y) * cw + x] = 1;
            }
        }
    });
    if (std::find(cvalid.begin(), cvalid.end(), 0) != cvalid.end())
        Fill(coarse, cvalid, cw, ch, false);
    ParallelBlocks(h, rowsAtOnce, [&](size_t from, size_t to) {
        for (uint32_t y = static_cast<uint32_t>(from); y < to; ++y)
            for (uint32_t x = 0; x < w; ++x)
                if (!valid[size_t(y) * w + x])
                    img[size_t(y) * w + x] = coarse[size_t(y / 2) * cw + x / 2];
    });
}

} // namespace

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

BranchOptions detail::BranchesOf(const Material::Impl::Generator& g, const BakeOptions& options, const ExprContext& once) {
    const Vec3 way = g.direction.empty() ? Vec3{} : Normalised(DirectionOf(g, options));
    return {g.amount.eval(once).v[0],
            {.way = way, .least = g.sizeMin, .most = g.sizeMax, .turn = g.angle * 0.017453293f, .width = g.width, .wander = g.meander,
             .spread = g.uneven, .side = g.sideways, .jagged = g.jagged, .follow = g.follow, .splits = g.splits, .twigs = g.splits ? g.twigs : 0},
            g.imperfections ? &*g.imperfections : nullptr, g.growth ? &*g.growth : nullptr};
}

MaskLook GetMaskLook(const Look& look) {
    const Material* material = look.material ? look.material : Material::Builtin("worn_paint");
    const Material::Impl& m = material->impl();
    MaskLook out;
    if (!m.mask.on)
        return out;
    const std::vector<Val> params = ParamsOf(m, look);
    ExprContext c;
    c.params = params.data();
    const Val a = m.mask.albedo.eval(c);
    for (int k = 0; k < 3; ++k)
        out.albedo[k] = a.v[a.n == 1 ? 0 : k];
    out.roughness = m.mask.roughness.eval(c).v[0];
    out.metalness = m.mask.metalness.eval(c).v[0];
    for (int k = 0; k < 3; ++k)
        out.weight[k] = m.mask.weight[k].eval(c).v[0];
    out.noiseMax = m.mask.noiseMax;
    out.on = true;
    return out;
}

DetailLook GetDetailLook(const Look& look) {
    const Material* material = look.material ? look.material : Material::Builtin("worn_paint");
    const Material::Impl& m = material->impl();
    DetailLook out;
    if (m.detailLayers.empty() && !m.fine.on)
        return out;
    const std::vector<Val> params = ParamsOf(m, look);
    ExprContext c;
    c.params = params.data();
    if (m.fine.on) {
        const Material::Impl::Fine& f = m.fine;
        DetailLook::Fine& o = out.fine;
        o.on = true;
        o.brush[0] = f.brushFrequency, o.brush[1] = f.brushOctaves, o.brush[2] = f.brushStretch;
        o.grain[0] = f.grainFrequency, o.grain[1] = f.grainOctaves;
        o.scratches[0] = f.scratchCount;
        o.scratches[1] = f.scratchLength[0], o.scratches[2] = f.scratchLength[1];
        o.scratches[3] = f.scratchWidth[0], o.scratches[4] = f.scratchWidth[1];
        o.roughness[0] = f.roughBrush.eval(c).v[0], o.roughness[1] = f.roughGrain.eval(c).v[0];
        o.albedo[0] = f.albedoBrush.eval(c).v[0], o.albedo[1] = f.albedoGrain.eval(c).v[0];
        o.scratch[0] = f.scratchAlbedo.eval(c).v[0], o.scratch[1] = f.scratchAdd.eval(c).v[0];
        o.scratch[2] = f.scratchRough.eval(c).v[0], o.scratch[3] = f.scratchStrength.eval(c).v[0];
        o.scratchFilm = f.scratchFilm.eval(c).v[0];
        o.anisotropy = Clamp01(f.anisotropy.eval(c).v[0]);
        return out;
    }
    for (const Material::Impl::DetailNoise& n : m.detailNoise)
        out.noise.push_back({n.frequency, double(n.octaves), n.amount});
    for (const Material::Impl::DetailLayer& d : m.detailLayers) {
        DetailLook::Layer l;
        const Val a = d.albedo.eval(c);
        for (int k = 0; k < 3; ++k)
            l.albedo[k] = a.v[a.n == 1 ? 0 : k];
        l.roughness = d.roughness.eval(c).v[0];
        l.metalness = d.metalness.eval(c).v[0];
        l.film = d.film.eval(c).v[0], l.filmThickness = d.thickness.eval(c).v[0];
        out.layers.push_back(l);
    }
    return out;
}

namespace {

// Value noise on a lattice of px x py cells that wraps, 0..1.
float Tiled(float x, float y, int px, int py, uint64_t seed) {
    const float fx = std::floor(x), fy = std::floor(y);
    const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
    auto sm = [](float t) { return t * t * t * (t * (t * 6 - 15) + 10); };
    const float tx = sm(x - fx), ty = sm(y - fy);
    auto at = [&](int i, int j) {
        const int64_t wx = ((i % px) + px) % px, wy = ((j % py) + py) % py;
        return shared::Unit(Mix64(seed ^ Mix64(uint64_t(wx) ^ Mix64(uint64_t(wy) ^ Mix64(0)))));
    };
    return Mix(Mix(at(ix, iy), at(ix + 1, iy), tx), Mix(at(ix, iy + 1), at(ix + 1, iy + 1), tx), ty);
}
// Octaves of it over a tile (u, v in 0..1), fu and fv the first's cycles over it, each octave's rounded to whole ones.
float TiledFbm(float u, float v, float fu, float fv, int octaves, uint64_t seed) {
    float sum = 0, amp = 1, norm = 0;
    for (int o = 0; o < octaves; ++o) {
        const int pu = std::max(1, static_cast<int>(std::lround(fu))), pv = std::max(1, static_cast<int>(std::lround(fv)));
        sum += amp * Tiled(u * pu, v * pv, pu, pv, seed + o * 7919);
        norm += amp;
        amp *= 0.5f;
        fu *= 2.03f, fv *= 2.03f;
    }
    return sum / norm;
}

} // namespace

Image DetailNoise(const DetailLook& look, uint32_t size, float tile, uint64_t seed) {
    Image out{size, size, std::vector<uint8_t>(size_t(size) * size * 4)};
    ParallelRows(size, [&](uint32_t y) {
        for (uint32_t x = 0; x < size; ++x) {
            float v = 0.5f;
            for (size_t g = 0; g < look.noise.size(); ++g) {
                const float cycles = float(look.noise[g][0]) * tile;
                v += (TiledFbm((x + 0.5f) / size, (y + 0.5f) / size, cycles, cycles, int(look.noise[g][1]), seed + g * 1013) - 0.5f) *
                     float(look.noise[g][2]);
            }
            uint8_t* px = &out.rgba[(size_t(y) * size + x) * 4];
            px[0] = px[1] = px[2] = static_cast<uint8_t>(shared::Byte(v));
            px[3] = 255;
        }
    });
    return out;
}

Image FineDetail(const DetailLook& look, uint32_t size, float tile, uint64_t seed) {
    const DetailLook::Fine& f = look.fine;
    // The scratches: straight strokes, slightly bowed, each a random depth
    // (its value, 0.4-1), wrapped round the tile.
    struct Stroke {
        float x0, y0, dx, dy, length, half, bow, value;
    };
    const float shortest = float(f.scratches[1]), longest = float(f.scratches[2]), thinnest = float(f.scratches[3]), widest = float(f.scratches[4]);
    std::vector<Stroke> strokes;
    Rng rng{Mix64(seed ^ 0x5c7a7c4e5ULL)};
    for (int i = 0; i < static_cast<int>(f.scratches[0]); ++i) {
        Stroke k;
        k.x0 = rng.next() * tile, k.y0 = rng.next() * tile;
        // mostly along one of a few directions (things slid the same way), some anywhere
        // (each draw its own statement: the same order on every compiler)
        const float pick = rng.next(), axis = rng.next(), jitter = rng.next();
        const float angle = pick < 0.6f ? (std::floor(axis * 3) * 1.047f + 0.25f * (jitter - 0.5f)) : axis * 3.14159f;
        k.dx = shared::Cos(angle), k.dy = shared::Sin(angle);
        const float t = rng.next();
        k.length = shortest + (longest - shortest) * t * t;
        k.half = 0.5f * (thinnest + (widest - thinnest) * rng.next());
        k.bow = (rng.next() - 0.5f) * 0.04f * k.length;
        k.value = 0.4f + 0.6f * rng.next();
        strokes.push_back(k);
    }
    const float texel = tile / size;
    const float brush = float(f.brush[0]) * tile, stretch = float(f.brush[2]), grain = float(f.grain[0]) * tile;   // cycles over the tile
    const int brushOctaves = static_cast<int>(f.brush[1]), grainOctaves = static_cast<int>(f.grain[1]);
    Image out{size, size, std::vector<uint8_t>(size_t(size) * size * 4)};
    ParallelRows(size, [&](uint32_t y) {
        for (uint32_t x = 0; x < size; ++x) {
            const float u = (x + 0.5f) / size, v = (y + 0.5f) / size;
            const float r = brush > 0 ? TiledFbm(u, v, brush * stretch, brush, brushOctaves, seed + 11) : 0.5f;
            const float g = brush > 0 ? TiledFbm(u, v, brush, brush, brushOctaves, seed + 23) : 0.5f;
            const float b = grain > 0 ? TiledFbm(u, v, grain, grain, grainOctaves, seed + 37) : 0.5f;
            float a = 0;
            const float px = u * tile, py = v * tile;
            for (const Stroke& k : strokes) {
                // the nearest wrapped copy of the point, in the stroke's frame
                float ox = px - k.x0, oy = py - k.y0;
                ox -= tile * std::round(ox / tile), oy -= tile * std::round(oy / tile);
                const float along = ox * k.dx + oy * k.dy;
                if (along < 0 || along > k.length)
                    continue;
                const float s = along / k.length;
                const float across = std::abs(-ox * k.dy + oy * k.dx - k.bow * 4 * s * (1 - s));
                // tapered at both ends, a pixel of antialiasing
                const float half = k.half * std::min(1.0f, 6 * std::min(s, 1 - s) + 0.3f);
                a = std::max(a, Clamp01((half + 0.5f * texel - across) / texel) * k.value);
            }
            uint8_t* p = &out.rgba[(size_t(y) * size + x) * 4];
            p[0] = static_cast<uint8_t>(shared::Byte(r));
            p[1] = static_cast<uint8_t>(shared::Byte(g));
            p[2] = static_cast<uint8_t>(shared::Byte(b));
            p[3] = static_cast<uint8_t>(shared::Byte(a));
        }
    });
    return out;
}

namespace {

// The placement mask's placement at half the texels, chart by chart: a half texel is its 2 x 2 texels' chart (most of them),
// the mean over those inside it; one with none takes its same-chart neighbours' (so filtering inside a chart reads only that
// chart), the rest filled. Empty if it is 0 everywhere.
Image HalfMask(const SurfaceMaps& surface, const std::vector<float>& placement) {
    if (std::none_of(placement.begin(), placement.end(), [](float v) { return v * 255 >= 0.5f; }))
        return {};
    const uint32_t W = surface.width, H = surface.height;
    const uint32_t W2 = std::max(1u, W / 2), H2 = std::max(1u, H / 2);
    const size_t N2 = size_t(W2) * H2;
    std::vector<float> half(N2, 0.0f);
    std::vector<int32_t> halfChart(N2, -1);
    std::vector<uint8_t> have(N2, 0);
    ParallelRows(H2, [&](uint32_t y) {
        for (uint32_t x = 0; x < W2; ++x) {
            int32_t ids[4];
            int n = 0;
            for (uint32_t dy = 0; dy < 2; ++dy)
                for (uint32_t dx = 0; dx < 2; ++dx) {
                    const uint32_t sx = x * 2 + dx, sy = y * 2 + dy;
                    if (sx < W && sy < H && surface.chart[size_t(sy) * W + sx] >= 0)
                        ids[n++] = surface.chart[size_t(sy) * W + sx];
                }
            if (!n)
                continue;
            int32_t best = ids[0];
            int bestCount = 0;
            for (int i = 0; i < n; ++i) {
                const int count = static_cast<int>(std::count(ids, ids + n, ids[i]));
                if (count > bestCount)
                    best = ids[i], bestCount = count;
            }
            const size_t h = size_t(y) * W2 + x;
            halfChart[h] = best;
            float sum = 0;
            int inside = 0;
            for (uint32_t dy = 0; dy < 2; ++dy)
                for (uint32_t dx = 0; dx < 2; ++dx) {
                    const uint32_t sx = x * 2 + dx, sy = y * 2 + dy;
                    const size_t j = size_t(sy) * W + sx;
                    if (sx < W && sy < H && surface.chart[j] == best && surface.dist[j] < kInside)
                        sum += placement[j], ++inside;
                }
            if (inside) {
                half[h] = sum / float(inside);
                have[h] = 1;
            }
        }
    });
    for (int round = 0; round < 8; ++round) {
        std::vector<uint8_t> next = have;
        std::atomic<bool> grew{false};
        ParallelRows(H2, [&](uint32_t y) {
            for (uint32_t x = 0; x < W2; ++x) {
                const size_t h = size_t(y) * W2 + x;
                if (have[h] || halfChart[h] < 0)
                    continue;
                float sum = 0;
                int n = 0;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = int(x) + dx, ny = int(y) + dy;
                        if (nx < 0 || ny < 0 || nx >= int(W2) || ny >= int(H2))
                            continue;
                        const size_t q = size_t(ny) * W2 + nx;
                        if (have[q] && halfChart[q] == halfChart[h])
                            sum += half[q], ++n;
                    }
                if (n) {
                    half[h] = sum / float(n);
                    next[h] = 1;
                    grew = true;
                }
            }
        });
        have = std::move(next);
        if (!grew)
            break;
    }
    std::vector<std::array<float, 4>> grey(N2);
    for (size_t i = 0; i < N2; ++i)
        grey[i] = {half[i], half[i], half[i], 1};
    Fill(grey, have, W2, H2);
    Image out{W2, H2, std::vector<uint8_t>(N2 * 4)};
    bool any = false;
    for (size_t i = 0; i < N2; ++i)
        for (int k = 0; k < 4; ++k) {
            out.rgba[i * 4 + k] = static_cast<uint8_t>(shared::Byte(grey[i][k]));
            any = any || (k == 0 && out.rgba[i * 4] != 0);
        }
    return any ? out : Image{};   // (the mean of a few faint texels: none at half size)
}

} // namespace

float detail::OfParams(const Expr& e, const std::vector<Val>& params) {
    ExprContext c;
    c.params = params.data();
    return e.eval(c).v[0];
}

void detail::KeepHeights(Textures& t, const std::vector<float>& own, const std::vector<float>& variant, const std::vector<uint8_t>& valid,
                         uint32_t w, uint32_t h) {
    // One range for both, so that a renderer can go from one to the other.
    float least = 1e30f, most = -1e30f;
    for (const std::vector<float>* heights : {&own, &variant})
        for (size_t i = 0; i < heights->size(); ++i)
            if (valid[i])
                least = std::min(least, (*heights)[i]), most = std::max(most, (*heights)[i]);
    if (!(least <= most))
        return;
    const auto kept = [&](const std::vector<float>& heights) {
        HeightImage out{w, h, {}, least, most};
        if (heights.empty())
            return HeightImage{};
        std::vector<std::array<float, 4>> filled(heights.size());
        for (size_t i = 0; i < heights.size(); ++i)
            filled[i] = {valid[i] ? heights[i] : 0.0f, 0, 0, 0};
        Fill(filled, valid, w, h, false);
        out.values.resize(heights.size());
        ParallelBlocks(heights.size(), 65536, [&](size_t from, size_t to) {
            for (size_t i = from; i < to; ++i)
                out.values[i] = most > least ? static_cast<uint16_t>(shared::Clamp01(shared::Div(filled[i][0] - least, most - least)) * 65535.0f + 0.5f) : 0;
        });
        return out;
    };
    t.height = kept(own), t.variantHeight = kept(variant);
}

FilmLook GetFilmLook(const Look& look) {
    const Material* material = look.material ? look.material : Material::Builtin("worn_paint");
    const Material::Impl& m = material->impl();
    if (m.extra.what != Material::Impl::SecondLook::Film)
        return {};
    const std::vector<Val> params = ParamsOf(m, look);
    return {true, detail::OfParams(m.extra.index, params), detail::OfParams(m.extra.least, params), detail::OfParams(m.extra.most, params)};
}

Textures Bake(const Mesh& mesh, const Atlas& atlas, const Pose& pose, const Look& look, const PointCloud& scene,
              const std::vector<Contact>& contacts, const BakeOptions& options) {
    const Material* material = look.material ? look.material : Material::Builtin("worn_paint");
    const Material::Impl& m = material->impl();
    const std::vector<Val> params = ParamsOf(m, look);
    const uint32_t W = atlas.width, H = atlas.height;
    const size_t N = size_t(W) * H;
    const uint64_t seed = Mix64(look.seed);

    StageTimer timer{options.name ? options.name : ""};
    // 1. Where each texel is on the solid, and the stages that make its maps (plan.hpp).
    SurfaceMaps surface = TraceSurface(mesh, atlas, pose);
    surface.tile = options.tile;
    timer.lap(std::format("trace {}x{}", W, H));
    const BakePlan plan = PlanOf(m, options, !contacts.empty());
    for (size_t i = surface.maps.size(); i < plan.maps.size(); ++i)
        surface.add(plan.maps[i]);
    OwnPoints points = PointsOf(mesh, pose, surface.texel, options.clip, seed);
    timer.lap(std::format("points {}+{}", points.fine.size(), points.broad.size()));
    ExprContext base;
    base.params = params.data();
    base.maps = &surface;
    base.seed = seed;
    StockFrame stock;
    if (m.stock >= 0) {
        stock = StockOf(m, params, pose);
        base.stock = &stock;
    }

    // 2. The stages. The wear split: what each map is with the placement neutral, in neutralOf (its own values if it reads none).
    const Weathering& w = options.weathering;
    const bool split = options.split;
    std::vector<std::vector<float>> neutralValues(plan.maps.size());
    std::vector<const std::vector<float>*> neutralOf;
    for (size_t i = 0; i < plan.maps.size(); ++i) {
        const bool own = plan.neutral[i] == PlannedStage::Same;
        if (!own)
            neutralValues[i].assign(N, 0.0f);
        neutralOf.push_back(own ? &surface.maps[i].values : &neutralValues[i]);
    }
    ExprContext neutralBase = base;
    neutralBase.mapValues = neutralOf.data();
    const auto draw = [&](const PlannedStage& s) {
        if (s.left)
            return;
        if (s.kind == PlannedStage::Round)
            return MeasureRound(surface, points, scene);
        if (s.kind == PlannedStage::Contact)
            return MeasureContacts(surface, contacts);
        const Material::Impl::Generator& g = *s.generator;
        const auto into = [&](const ExprContext& ctx, bool neutral, std::vector<float>& out, std::vector<float>* second) {
            const Vec3 toward = Normalised(g.type == "flow" && g.direction.empty() ? w.up : DirectionOf(g, options));
            if (g.type == "scratches")
                DrawScratches(surface, atlas, g.amount.eval(base).v[0], g.density, g.width, ctx, out);
            else if (g.type == "branches")
                DrawBranches(surface, atlas, g.density, ctx, BranchesOf(g, options, base), out, *second);
            else if (g.type == "blur")
                DrawBlur(surface, g.density, ctx, g.radius, out);
            else if (g.type == "flecks")
                DrawFlecks(surface, atlas, g.amount.eval(base).v[0], g.density, ctx, g.sizeMin, g.sizeMax, g.smear,
                           neutral && s.placed ? Vec3{} : toward, out);
            else if (g.type == "flow")
                DrawFlow(surface, atlas, options.occluders, g.density, ctx,
                         {.up = g.direction.empty() ? toward : toward * -1, .seeds = g.seeds, .length = g.length, .width = g.width,
                          .meander = g.meander, .spread = g.spread},
                         out, *second);
            else if (g.type == "facing")
                DrawFacing(surface, toward, g.side, out);
            else
                DrawExposure(surface, options.occluders, toward, g.direction == "normal", g.cone, g.reach, g.rays, out);
        };
        into(base, options.neutral, surface.maps[s.map].values, s.maps > 1 ? &surface.maps[s.map + 1].values : nullptr);
        if (s.neutral == PlannedStage::Again)
            into(neutralBase, true, neutralValues[s.map], s.maps > 1 ? &neutralValues[s.map + 1] : nullptr);
    };
    std::vector<char> drawn(plan.stages.size(), 0);
    const auto drawAll = [&](const std::vector<char>* which) {
        for (size_t i = 0; i < plan.stages.size(); ++i)
            if (!drawn[i] && (!which || (*which)[i])) {
                draw(plan.stages[i]);
                drawn[i] = 1;
                timer.lap(plan.stages[i].name);
            }
    };

    // 3. The material, texel by texel: its lets, then its layers bottom to top.
    // With the runtime detail layer: its chip layers paint only their height,
    // and their fields go to the pbr texture's R and A (0.5 + field - at, the
    // layer above 0.5 once the renderer adds the noise; raised to what the
    // layer covers whatever the noise).
    const bool detailed = look.detail && !m.detailLayers.empty();
    // With the fine detail: the lets it stands in for take their stand-ins,
    // its amount goes to the pbr texture's R, and the height is left out
    // unless it keeps normals.
    const bool fine = look.detail && m.fine.on;
    std::vector<const Expr*> letExpr(m.lets.size());
    for (size_t i = 0; i < m.lets.size(); ++i)
        letExpr[i] = &m.lets[i].expr;
    if (fine)
        for (const auto& [let, e] : m.fine.standIns)
            letExpr[let] = &e;
    const bool hasHeight = m.hasHeight && !(fine && !m.fine.normals);
    std::vector<char> cutLater(m.layers.size(), 0);
    if (detailed)
        for (const Material::Impl::DetailLayer& d : m.detailLayers)
            cutLater[d.layer] = 1;
    // The placement mask: left out of the intrinsic bake and the variant (the renderer draws it), its
    // noise in the albedo's alpha.
    const bool masked = (split || options.neutral) && m.mask.on;
    std::vector<char> skip(m.layers.size(), 0);
    if (masked)
        skip[m.mask.layer] = 1;
    std::string why;
#ifdef PATINA_WEBGL2
    // On the host's WebGL2 context, if it gave one (patina_use_webgl2): from the first stage it can do to the last 8 bits,
    // read back once.
    if (gl::Ready() && N && !options.masksAsAlbedo) {
        const std::vector<char> here = plan.here(gl::Can);
        drawAll(&here);
        if (std::optional<gl::Baked> baked = gl::Bake({.m = m, .params = params, .surface = surface, .atlas = atlas, .plan = plan,
                                                       .here = here, .neutralValues = neutralValues, .points = points, .scene = scene,
                                                       .contacts = contacts, .options = options, .stock = m.stock >= 0 ? &stock : nullptr,
                                                       .seed = seed, .detailed = detailed, .fine = fine, .masked = masked, .height = hasHeight}, why)) {
            timer.lap("webgl2");
            Textures out;
            out.by = "webgl2";
            out.albedo = std::move(baked->albedo), out.pbr = std::move(baked->pbr), out.masks = std::move(baked->masks);
            out.normal = std::move(baked->normal), out.extra = std::move(baked->extra);
            std::vector<uint8_t> valid(N);
            for (size_t i = 0; i < N; ++i)
                valid[i] = surface.chart[i] >= 0;
            if (split && !(baked->variantAlbedo.rgba == out.albedo.rgba && baked->variantPbr.rgba == out.pbr.rgba &&
                           baked->variantNormal.rgba == out.normal.rgba && baked->variantExtra.rgba == out.extra.rgba)) {
                out.variantAlbedo = std::move(baked->variantAlbedo), out.variantPbr = std::move(baked->variantPbr);
                out.variantNormal = std::move(baked->variantNormal), out.variantExtra = std::move(baked->variantExtra);
            }
            if (split && m.mask.on)
                out.placementMask = HalfMask(surface, baked->placement);
            if (!baked->height.empty())
                detail::KeepHeights(out, baked->height, out.variantAlbedo.rgba.empty() ? std::vector<float>{} : baked->variantHeight, valid, W, H);
            timer.lap("placement mask");
            return out;
        }
    }
#endif
    drawAll(nullptr);

    const bool extra = m.extra.what != Material::Impl::SecondLook::None;
    const float extraLeast = extra ? detail::OfParams(m.extra.least, params) : 0, extraMost = extra ? detail::OfParams(m.extra.most, params) : 1;
    // A texel's whole material, from its lets.
    struct Texel {
        std::array<float, 4> albedo, rough, mask, extra;   // (extra: two numbers, 0 and 1)
        float height = 0;
    };
    auto shade = [&](ExprContext& c, const Val* lets) {
        Texel t{};
        c.lets = lets;
        Val channel[Material::Impl::kChannels] = {Val{{0, 0, 0}, 3}, Val{{1, 0, 0}, 1}, Val{{0, 0, 0}, 1},
                                                  Val{{0, 0, 0}, 1}, Val{{0, 0, 0}, 1}, Val{{extraLeast, 0, 0}, 1}};
        Val under[4];
        c.under = under;
        for (size_t li = 0; li < m.layers.size(); ++li) {
            if (skip[li])
                continue;
            if (m.readsUnder)
                std::copy(channel, channel + 4, under);
            for (const Material::Impl::Op& op : m.layers[li].ops) {
                if (cutLater[li] && op.channel != Material::Impl::Height)
                    continue;
                Val& below = channel[op.channel];
                c.below = below;
                const Val to = op.to.eval(c);
                const float t = op.blend ? op.mask.eval(c).v[0] : 0;
                for (int k = 0; k < below.n; ++k) {
                    const float v = to.v[to.n == 1 ? 0 : k];
                    below.v[k] = op.blend ? shared::Mix(below.v[k], v, t) : v;
                }
            }
        }
        c.under = nullptr;
        for (int k = 0; k < 3; ++k)
            t.mask[k] = m.debug[k] < 0 ? 0.0f : lets[m.debug[k]].v[0];
        t.mask[3] = 1;
        const Val& a = channel[Material::Impl::Albedo];
        const float alpha = masked ? shared::Clamp01(lets[m.mask.noise].v[0] / static_cast<float>(m.mask.noiseMax)) : 1.0f;
        t.albedo = {a.v[0], a.v[1], a.v[2], alpha};
        t.rough = {1, channel[Material::Impl::Roughness].v[0], channel[Material::Impl::Metalness].v[0], 1};
        if (detailed)
            for (size_t k = 0; k < m.detailLayers.size(); ++k) {
                const Material::Impl::DetailLayer& d = m.detailLayers[k];
                const float f = shared::Clamp01(0.5f + d.field.eval(c).v[0] - static_cast<float>(d.at));
                t.rough[k == 0 ? 0 : 3] = std::max(f, shared::Clamp01(d.others.eval(c).v[0]));
            }
        if (fine)
            t.rough[0] = shared::Clamp01(m.fine.amount.eval(c).v[0]);
        if (extra) {
            t.extra[3] = 1;
            t.extra[0] = shared::Clamp01(channel[Material::Impl::Extra].v[0]);
            t.extra[1] = shared::Clamp01(shared::Div(channel[Material::Impl::ExtraDepth].v[0] - extraLeast, extraMost - extraLeast));
        }
        if (hasHeight)
            t.height = channel[Material::Impl::Height].v[0];
        return t;
    };
    auto evalLets = [&](const ExprContext& c, Val* lets) {
        ExprContext cc = c;
        cc.lets = lets;
        for (size_t li = 0; li < m.lets.size(); ++li) {
            const Material::Impl::Let& let = m.lets[li];
            const Val v = letExpr[li]->eval(cc);
            if (let.count == 2) {
                lets[let.first] = Val{{v.v[0], 0, 0}, 1};
                lets[let.first + 1] = Val{{v.v[1], 0, 0}, 1};
            } else {
                lets[let.first] = v;
            }
        }
    };
    // Several points a texel ("samples"): the texel at each, averaged. The points are spread over the texel along
    // the atlas's own axes, on the solid (from the texels beside it in its chart; none beside it: along that axis none).
    using Step = std::array<float, 3>;
    auto across = [&](size_t idx, size_t step, bool hasBefore, bool hasAfter) -> Step {
        const int32_t chart = surface.chart[idx];
        const bool before = hasBefore && surface.chart[idx - step] == chart, after = hasAfter && surface.chart[idx + step] == chart;
        if (!before && !after)
            return {};
        const Step &a = surface.position[before ? idx - step : idx], &b = surface.position[after ? idx + step : idx];
        const float share = before && after ? 0.5f : 1.0f;
        return {(b[0] - a[0]) * share, (b[1] - a[1]) * share, (b[2] - a[2]) * share};
    };
    // The texel over its bands (bands.glsl), at each point; into `placement`, if given, the placement mask's let at its centre.
    auto judged = [&](ExprContext& c, Val* lets, const Step& dx, const Step& dy, float* placement) {
        const Step& centre = surface.position[c.index];
        Texel sum{};
        if (placement)
            *placement = 0;
        EachBand(c, [&](float part) {
            shared::Bands of{c};
            const int samples = of.BandPoints(c.band, m.samples);
            c.samples = samples, c.point = of.BandWhole(c.band);
            if (placement || samples == 1)
                evalLets(c, lets);
            if (placement)
                *placement += part * lets[m.mask.placement].v[0];
            const float share = part / static_cast<float>(samples * samples);
            for (int j = 0; j < samples; ++j)
                for (int i = 0; i < samples; ++i) {
                    if (samples > 1) {
                        const float n = static_cast<float>(samples), u = (i + 0.5f) / n - 0.5f, v = (j + 0.5f) / n - 0.5f;
                        c.position = {centre[0] + dx[0] * u + dy[0] * v, centre[1] + dx[1] * u + dy[1] * v, centre[2] + dx[2] * u + dy[2] * v};
                        evalLets(c, lets);
                    }
                    const Texel t = shade(c, lets);
                    for (int k = 0; k < 4; ++k)
                        sum.albedo[k] += share * t.albedo[k], sum.rough[k] += share * t.rough[k], sum.mask[k] += share * t.mask[k], sum.extra[k] += share * t.extra[k];
                    sum.height += share * t.height;
                }
            c.position = FromFloat(centre), c.samples = m.samples, c.point = false;
        });
        return sum;
    };
    base.samples = m.samples;
    // The placed maps' indices, to see where the placement changes a texel.
    std::vector<int> placedIndices;
    for (size_t i = 0; i < plan.maps.size(); ++i)
        if (plan.neutral[i] != PlannedStage::Same)
            placedIndices.push_back(static_cast<int>(i));

    std::vector<std::array<float, 4>> albedo(N), rough(N), mask(N), extras(extra ? N : 0), vExtras(extra && split ? N : 0);
    std::vector<float> height(hasHeight ? N : 0, 0.0f);
    std::vector<uint8_t> valid(N, 0);
    // split: the variant (placed, below the mask) where it differs, and the mask's placement
    std::vector<std::array<float, 4>> vAlbedo(split ? N : 0), vRough(split ? N : 0);
    std::vector<float> vHeight(split && hasHeight ? N : 0, 0.0f), placement(split && m.mask.on ? N : 0, 0.0f);
    std::vector<uint8_t> differs(split ? N : 0, 0);
    ParallelRows(H, [&](uint32_t y) {
        std::vector<Val> lets(m.letCount);
        ExprContext c = base;
        ExprContext cn = base;
        if (split)
            cn.mapValues = neutralOf.data();
        for (uint32_t x = 0; x < W; ++x) {
            const size_t idx = size_t(y) * W + x;
            if (surface.chart[idx] < 0)
                continue;
            valid[idx] = 1;
            c.index = cn.index = idx;
            c.position = cn.position = FromFloat(surface.position[idx]);
            c.normal = cn.normal = FromFloat(surface.normal[idx]);
            Step dx{}, dy{};
            if (m.samples > 1 || surface.wide[0] < 1)
                dx = across(idx, 1, x > 0, x + 1 < W), dy = across(idx, W, y > 0, y + 1 < H);
            if (!split) {
                const Texel t = judged(c, lets.data(), dx, dy, nullptr);
                albedo[idx] = t.albedo, rough[idx] = t.rough, mask[idx] = t.mask;
                if (hasHeight)
                    height[idx] = t.height;
                if (extra)
                    extras[idx] = t.extra;
                continue;
            }
            // the placement reaches this texel (else the two looks are the same, bit for bit)
            bool reached = false;
            for (int i : placedIndices)
                if (surface.maps[i].values[idx] != (*neutralOf[i])[idx]) {
                    reached = true;
                    break;
                }
            float placed = 0;
            float* const toPlaced = m.mask.on ? &placed : nullptr;
            const Texel ti = judged(cn, lets.data(), dx, dy, reached ? nullptr : toPlaced);
            const Texel tf = reached ? judged(c, lets.data(), dx, dy, toPlaced) : ti;
            albedo[idx] = ti.albedo, rough[idx] = ti.rough, mask[idx] = ti.mask;
            if (hasHeight)
                height[idx] = ti.height;
            if (m.mask.on)
                placement[idx] = shared::Clamp01(placed);
            vAlbedo[idx] = tf.albedo, vRough[idx] = tf.rough;
            if (extra)
                extras[idx] = ti.extra, vExtras[idx] = tf.extra;
            if (hasHeight)
                vHeight[idx] = tf.height;
            differs[idx] = reached;
        }
    });

    timer.lap("material");
    // 4. The height's slopes as a normal: differences across each texel within
    //    its chart (one-sided at the chart's edge), in metres over the chart's
    //    texel size.
    auto normalOf = [&](const std::vector<float>& heights) {
        std::vector<std::array<float, 4>> normal(N);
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
        Fill(normal, valid, W, H);
        return normal;
    };
    std::vector<std::array<float, 4>> normal = hasHeight ? normalOf(height) : std::vector<std::array<float, 4>>{};
    if (options.masksAsAlbedo)
        for (size_t i = 0; i < N; ++i)
            if (valid[i])
                albedo[i] = {mask[i][0] * 0.8f, mask[i][1] * 0.8f, mask[i][2] * 0.8f, 1};
    Fill(albedo, valid, W, H);
    Fill(rough, valid, W, H);
    if (extra)
        Fill(extras, valid, W, H);

    auto toAlbedo = [&](const std::vector<std::array<float, 4>>& a) {
        Image img{W, H, std::vector<uint8_t>(N * 4)};
        ParallelBlocks(N, 16384, [&](size_t from, size_t to) {
            for (size_t i = from; i < to; ++i)
                for (int k = 0; k < 4; ++k)
                    img.rgba[i * 4 + k] = static_cast<uint8_t>(shared::Byte(k < 3 ? shared::ToSrgb(a[i][k]) : a[i][k]));
        });
        return img;
    };
    auto toLinear = [&](const std::vector<std::array<float, 4>>& a) {
        Image img{W, H, std::vector<uint8_t>(N * 4)};
        ParallelBlocks(N, 65536, [&](size_t from, size_t to) {
            for (size_t i = from; i < to; ++i)
                for (int k = 0; k < 4; ++k)
                    img.rgba[i * 4 + k] = static_cast<uint8_t>(shared::Byte(a[i][k]));
        });
        return img;
    };
    Textures out;
    out.albedo = toAlbedo(albedo);
    out.masks = toLinear(mask);
    if (hasHeight)
        out.normal = toLinear(normal);
    if (extra)
        out.extra = toLinear(extras);
    // roughness and metalness at the albedo's size: thin chips along the
    // edges are a texel or two wide (R: 1 (255) without a detail layer)
    out.pbr = toLinear(rough);

    if (split) {
        // The variant, if any texel differs once in 8 bits.
        if (std::find(differs.begin(), differs.end(), 1) != differs.end()) {
            Fill(vAlbedo, valid, W, H);
            Fill(vRough, valid, W, H);
            Image va = toAlbedo(vAlbedo), vp = toLinear(vRough), vn, ve;
            bool same = va.rgba == out.albedo.rgba && vp.rgba == out.pbr.rgba;
            if (hasHeight) {
                vn = toLinear(normalOf(vHeight));
                same = same && vn.rgba == out.normal.rgba;
            }
            if (extra) {
                Fill(vExtras, valid, W, H);
                ve = toLinear(vExtras);
                same = same && ve.rgba == out.extra.rgba;
            }
            if (!same) {
                out.variantAlbedo = std::move(va);
                out.variantPbr = std::move(vp);
                if (hasHeight)
                    out.variantNormal = std::move(vn);
                out.variantExtra = std::move(ve);
            }
        }
        if (m.mask.on)
            out.placementMask = HalfMask(surface, placement);
    }
    out.why = std::move(why);
    if (hasHeight && options.height)
        detail::KeepHeights(out, height, out.variantAlbedo.rgba.empty() ? std::vector<float>{} : vHeight, valid, W, H);
    timer.lap("normal + 8-bit");
    return out;
}

} // namespace patina
