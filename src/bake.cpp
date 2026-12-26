#include <patina/bake.hpp>

#include "bake_inputs.hpp"
#include "flow.hpp"
#include "generators.hpp"
#include "material_impl.hpp"
#include "noise.hpp"
#include "surface.hpp"
#include "texelgrid.hpp"

#include <format>
#include <stdexcept>

namespace patina {

using namespace detail;

namespace {

// Fills the texels no face covers from their neighbours, coarser and coarser
// (push-pull), so mip levels and filtering never pull in black.
void Fill(std::vector<std::array<float, 4>>& img, const std::vector<uint8_t>& valid, uint32_t w, uint32_t h) {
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
                        sum[k] += img[size_t(sy) * w + sx][k];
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
        Fill(coarse, cvalid, cw, ch);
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
    if (!(Length(z) > 0.5) || !(Length(x) > 0.5) || !(scale->v[0] > 0))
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
    const std::array<double, 9>& r = g.partFrame ? options.partTurn : options.bodyTurn;
    const Vec3& v = g.vector;
    return g.direction == "up"     ? w.up
           : g.direction == "rain" ? w.rain
           : g.direction == "sun"  ? w.sun
                                   : Vec3{r[0] * v.x + r[1] * v.y + r[2] * v.z, r[3] * v.x + r[4] * v.y + r[5] * v.z,
                                          r[6] * v.x + r[7] * v.y + r[8] * v.z};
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
        o.anisotropy = std::clamp(f.anisotropy.eval(c).v[0], 0.0, 1.0);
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
        out.layers.push_back(l);
    }
    return out;
}

Image DetailNoise(const DetailLook& look, uint32_t size, double tile, uint64_t seed) {
    // Value noise on a lattice of `period` cells that wraps.
    auto noise = [&](double x, double y, int period, uint64_t s) {
        const double fx = std::floor(x), fy = std::floor(y);
        const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
        auto sm = [](double t) { return t * t * t * (t * (t * 6 - 15) + 10); };
        const double tx = sm(x - fx), ty = sm(y - fy);
        auto at = [&](int i, int j) {
            const int64_t wx = ((i % period) + period) % period, wy = ((j % period) + period) % period;
            return Lattice(wx, wy, 0, s);
        };
        const double a = Mix(at(ix, iy), at(ix + 1, iy), tx), b = Mix(at(ix, iy + 1), at(ix + 1, iy + 1), tx);
        return Mix(a, b, ty);
    };
    Image out{size, size, std::vector<uint8_t>(size_t(size) * size * 4)};
    ParallelRows(size, [&](uint32_t y) {
        for (uint32_t x = 0; x < size; ++x) {
            double v = 0.5;
            for (size_t g = 0; g < look.noise.size(); ++g) {
                double sum = 0, amp = 1, norm = 0, f = look.noise[g][0];
                for (int o = 0; o < int(look.noise[g][1]); ++o) {
                    const int period = std::max(1, static_cast<int>(std::lround(f * tile)));
                    sum += amp * noise((x + 0.5) / size * period, (y + 0.5) / size * period, period, seed + g * 1013 + o * 7919);
                    norm += amp;
                    amp *= 0.5;
                    f *= 2.03;
                }
                v += (sum / norm - 0.5) * look.noise[g][2];
            }
            const uint8_t b = static_cast<uint8_t>(std::lround(Clamp01(v) * 255));
            uint8_t* px = &out.rgba[(size_t(y) * size + x) * 4];
            px[0] = px[1] = px[2] = b;
            px[3] = 255;
        }
    });
    return out;
}

Image FineDetail(const DetailLook& look, uint32_t size, double tile, uint64_t seed) {
    const DetailLook::Fine& f = look.fine;
    // Value noise on a lattice of px x py cells that wraps.
    auto noise = [&](double x, double y, int px, int py, uint64_t s) {
        const double fx = std::floor(x), fy = std::floor(y);
        const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
        auto sm = [](double t) { return t * t * t * (t * (t * 6 - 15) + 10); };
        const double tx = sm(x - fx), ty = sm(y - fy);
        auto at = [&](int i, int j) {
            const int64_t wx = ((i % px) + px) % px, wy = ((j % py) + py) % py;
            return Lattice(wx, wy, 0, s);
        };
        const double a = Mix(at(ix, iy), at(ix + 1, iy), tx), b = Mix(at(ix, iy + 1), at(ix + 1, iy + 1), tx);
        return Mix(a, b, ty);
    };
    // fbm over the tile (u, v in 0..1), its octaves whole cycles across it
    auto fbm = [&](double u, double v, double fu, double fv, int octaves, uint64_t s) {
        double sum = 0, amp = 1, norm = 0;
        for (int o = 0; o < octaves; ++o) {
            const int pu = std::max(1, static_cast<int>(std::lround(fu * tile)));
            const int pv = std::max(1, static_cast<int>(std::lround(fv * tile)));
            sum += amp * noise(u * pu, v * pv, pu, pv, s + o * 7919);
            norm += amp;
            amp *= 0.5;
            fu *= 2.03, fv *= 2.03;
        }
        return sum / norm;
    };
    // The scratches: straight strokes, slightly bowed, each a random depth
    // (its value, 0.4-1), wrapped round the tile.
    struct Stroke {
        double x0, y0, dx, dy, length, half, bow, value;
    };
    std::vector<Stroke> strokes;
    Rng rng{Mix64(seed ^ 0x5c7a7c4e5ULL)};
    for (int i = 0; i < static_cast<int>(f.scratches[0]); ++i) {
        Stroke k;
        k.x0 = rng.next() * tile, k.y0 = rng.next() * tile;
        // mostly along one of a few directions (things slid the same way), some anywhere
        // (each draw its own statement: the same order on every compiler)
        const double pick = rng.next(), axis = rng.next(), jitter = rng.next();
        const double angle = pick < 0.6 ? (std::floor(axis * 3) * 1.047 + 0.25 * (jitter - 0.5)) : axis * 3.14159;
        k.dx = std::cos(angle), k.dy = std::sin(angle);
        const double t = rng.next();
        k.length = f.scratches[1] + (f.scratches[2] - f.scratches[1]) * t * t;
        k.half = 0.5 * (f.scratches[3] + (f.scratches[4] - f.scratches[3]) * rng.next());
        k.bow = (rng.next() - 0.5) * 0.04 * k.length;
        k.value = 0.4 + 0.6 * rng.next();
        strokes.push_back(k);
    }
    const double texel = tile / size;
    Image out{size, size, std::vector<uint8_t>(size_t(size) * size * 4)};
    ParallelRows(size, [&](uint32_t y) {
        for (uint32_t x = 0; x < size; ++x) {
            const double u = (x + 0.5) / size, v = (y + 0.5) / size;
            const double fq = f.brush[0], st = f.brush[2];
            const int bo = static_cast<int>(f.brush[1]);
            const double r = fq > 0 ? fbm(u, v, fq * st, fq, bo, seed + 11) : 0.5;
            const double g = fq > 0 ? fbm(u, v, fq, fq, bo, seed + 23) : 0.5;
            const double b = f.grain[0] > 0 ? fbm(u, v, f.grain[0], f.grain[0], static_cast<int>(f.grain[1]), seed + 37) : 0.5;
            double a = 0;
            const double px = u * tile, py = v * tile;
            for (const Stroke& k : strokes) {
                // the nearest wrapped copy of the point, in the stroke's frame
                double ox = px - k.x0, oy = py - k.y0;
                ox -= tile * std::round(ox / tile), oy -= tile * std::round(oy / tile);
                const double along = ox * k.dx + oy * k.dy;
                if (along < 0 || along > k.length)
                    continue;
                const double s = along / k.length;
                const double across = std::abs(-ox * k.dy + oy * k.dx - k.bow * 4 * s * (1 - s));
                // tapered at both ends, a pixel of antialiasing
                const double half = k.half * std::min(1.0, 6 * std::min(s, 1 - s) + 0.3);
                const double cover = Clamp01((half + 0.5 * texel - across) / texel);
                a = std::max(a, cover * k.value);
            }
            uint8_t* p = &out.rgba[(size_t(y) * size + x) * 4];
            p[0] = static_cast<uint8_t>(std::lround(Clamp01(r) * 255));
            p[1] = static_cast<uint8_t>(std::lround(Clamp01(g) * 255));
            p[2] = static_cast<uint8_t>(std::lround(Clamp01(b) * 255));
            p[3] = static_cast<uint8_t>(std::lround(Clamp01(a) * 255));
        }
    });
    return out;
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
    // 1-4. Where each texel is on the solid, and what the solid is like there.
    SurfaceMaps surface = MeasureSurface(mesh, atlas, pose, scene, contacts, options.clip, seed, options.name);

    timer.lap(std::format("surface {}x{}", W, H));
    ExprContext base;
    base.params = params.data();
    base.maps = &surface;
    base.seed = seed;
    StockFrame stock;
    if (m.stock >= 0) {
        stock = StockOf(m, params, pose);
        base.stock = &stock;
    }

    // 5. The generators' patterns.
    const Weathering& w = options.weathering;
    auto directionOf = [&](const Material::Impl::Generator& g) { return DirectionOf(g, options); };
    // The wear split: which maps read the placement (the contact map; a placed generator's; one whose
    // density reads such a map), and their neutral values (0; a tainted generator drawn again over
    // the neutral maps). neutralOf: each map's neutral values (its own if it reads no placement).
    const bool split = options.split;
    std::vector<char> placedMap;
    std::vector<std::vector<float>> neutralValues;
    std::vector<const std::vector<float>*> neutralOf;
    auto neutralPointers = [&] {
        placedMap.resize(surface.maps.size(), 0);
        neutralValues.resize(surface.maps.size());
        neutralOf.resize(surface.maps.size());
        for (size_t i = 0; i < surface.maps.size(); ++i)
            neutralOf[i] = placedMap[i] ? &neutralValues[i] : &surface.maps[i].values;
    };
    // (reserved: neutralOf points into it while generators are drawn)
    neutralValues.reserve(surface.maps.size() + 2 * m.generators.size() + 1);
    if (split) {
        const int contact = surface.find("contact");
        placedMap.assign(surface.maps.size(), 0);
        if (contact >= 0) {
            placedMap[contact] = 1;
            neutralValues.resize(surface.maps.size());
            neutralValues[contact].assign(N, 0.0f);
        }
        neutralPointers();
    }
    auto readsPlaced = [&](const Expr& e) {
        std::vector<int> maps, lets;
        e.references(maps, lets);
        for (int i : maps)
            if (i >= 0 && size_t(i) < placedMap.size() && placedMap[i])
                return true;
        return false;
    };
    for (const Material::Impl::Generator& g : m.generators) {
        struct Lap {
            StageTimer& t;
            std::string what;
            ~Lap() { t.lap(what); }
        } lap{timer, "gen:" + g.type + ":" + g.name};
        const size_t at = surface.maps.size();
        surface.add(g.name);
        std::vector<float>& out = surface.maps.back().values;
        // (neutral: the placement's generators stay 0; flecks keep their pattern, unsmeared)
        const bool placed = Material::Impl::Placed(g);
        // split: this generator's map reads the placement, and its neutral pass
        const bool tainted = split && (placed || ((g.type == "scratches" || g.type == "flecks" || g.type == "blur") &&
                                                  readsPlaced(g.density)));
        ExprContext neutralBase = base;
        if (split) {
            neutralPointers();
            neutralBase.mapValues = neutralOf.data();
        }
        auto neutralMap = [&](size_t i) -> std::vector<float>& {
            placedMap.resize(surface.maps.size(), 0);
            neutralValues.resize(surface.maps.size());
            placedMap[i] = 1;
            neutralValues[i].assign(N, 0.0f);
            return neutralValues[i];
        };
        if (g.type == "scratches") {
            DrawScratches(surface, atlas, g.amount.eval(base).v[0], g.density, base, out);
            if (tainted)
                DrawScratches(surface, atlas, g.amount.eval(base).v[0], g.density, neutralBase, neutralMap(at));
            continue;
        }
        if (g.type == "flecks" || g.type == "blur") {
            auto draw = [&](const ExprContext& ctx, bool neutral, std::vector<float>& into) {
                if (g.type == "blur")
                    DrawBlur(surface, g.density, ctx, g.radius, into);
                else
                    DrawFlecks(surface, atlas, g.amount.eval(base).v[0], g.density, ctx, g.sizeMin, g.sizeMax, g.smear,
                               neutral && placed ? Vec3{} : Normalised(directionOf(g)), into);
            };
            draw(base, options.neutral, out);
            if (tainted)
                draw(neutralBase, true, neutralMap(at));
            continue;
        }
        if (options.neutral && placed) {
            if (g.type == "flow")
                surface.add(g.name + "Deposit");   // (add() makes its maps 0)
            continue;
        }
        if (g.type == "flow") {
            surface.add(g.name + "Deposit");
            std::vector<float>& wet = surface.maps[surface.maps.size() - 2].values;
            DrawFlow(surface, atlas, options.occluders, g.density, base,
                     {.up = g.direction.empty() ? Normalised(w.up) : Normalised(directionOf(g)) * -1, .seeds = g.seeds, .length = g.length, .width = g.width, .meander = g.meander,
                      .spread = g.spread},
                     wet, surface.maps.back().values);
            if (split && placed) {
                neutralMap(at), neutralMap(at + 1);   // (downhill, or the body's way: none without the placement)
            } else if (split && readsPlaced(g.density)) {
                // (its own way, the part's, but from sources the placement moves: drawn again from neutral ones)
                neutralMap(at), neutralMap(at + 1);
                DrawFlow(surface, atlas, options.occluders, g.density, neutralBase,
                         {.up = Normalised(directionOf(g)) * -1, .seeds = g.seeds, .length = g.length, .width = g.width,
                          .meander = g.meander, .spread = g.spread},
                         neutralValues[at], neutralValues[at + 1]);
            }
            continue;
        }
        const Vec3 d = Normalised(directionOf(g));
        if (g.type == "facing")
            DrawFacing(surface, d, g.side, out);
        else
            DrawExposure(surface, options.occluders, d, g.direction == "normal", g.cone, g.reach, g.rays, out);
        if (tainted)
            neutralMap(at);
    }
    if (split)
        neutralPointers();

    // 6. The material, texel by texel: its lets, then its layers bottom to top.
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
    // A texel's whole material, from its lets.
    struct Texel {
        std::array<float, 4> albedo, rough, mask;
        float height = 0;
    };
    auto shade = [&](ExprContext& c, const Val* lets) {
        Texel t;
        c.lets = lets;
        Val channel[Material::Impl::kChannels] = {Val{{0, 0, 0}, 3}, Val{{1, 0, 0}, 1}, Val{{0, 0, 0}, 1},
                                                  Val{{0, 0, 0}, 1}};
        for (size_t li = 0; li < m.layers.size(); ++li) {
            if (skip[li])
                continue;
            for (const Material::Impl::Op& op : m.layers[li].ops) {
                if (cutLater[li] && op.channel != Material::Impl::Height)
                    continue;
                Val& below = channel[op.channel];
                c.below = below;
                const Val to = op.to.eval(c);
                const double t = op.blend ? op.mask.eval(c).v[0] : 0;
                for (int k = 0; k < below.n; ++k) {
                    const double v = to.v[to.n == 1 ? 0 : k];
                    below.v[k] = op.blend ? Mix(below.v[k], v, t) : v;
                }
            }
        }
        for (int k = 0; k < 3; ++k)
            t.mask[k] = m.debug[k] < 0 ? 0.0f : static_cast<float>(lets[m.debug[k]].v[0]);
        t.mask[3] = 1;
        const Val& a = channel[Material::Impl::Albedo];
        const float alpha = masked ? static_cast<float>(Clamp01(lets[m.mask.noise].v[0] / m.mask.noiseMax)) : 1.0f;
        t.albedo = {static_cast<float>(a.v[0]), static_cast<float>(a.v[1]), static_cast<float>(a.v[2]), alpha};
        t.rough = {1, static_cast<float>(channel[Material::Impl::Roughness].v[0]),
                   static_cast<float>(channel[Material::Impl::Metalness].v[0]), 1};
        if (detailed)
            for (size_t k = 0; k < m.detailLayers.size(); ++k) {
                const Material::Impl::DetailLayer& d = m.detailLayers[k];
                const double f = Clamp01(0.5 + d.field.eval(c).v[0] - d.at);
                t.rough[k == 0 ? 0 : 3] = static_cast<float>(std::max(f, Clamp01(d.others.eval(c).v[0])));
            }
        if (fine)
            t.rough[0] = static_cast<float>(Clamp01(m.fine.amount.eval(c).v[0]));
        if (hasHeight)
            t.height = static_cast<float>(channel[Material::Impl::Height].v[0]);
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
    auto across = [&](size_t idx, size_t step, bool hasBefore, bool hasAfter) -> Vec3 {
        const int32_t chart = surface.chart[idx];
        const bool before = hasBefore && surface.chart[idx - step] == chart, after = hasAfter && surface.chart[idx + step] == chart;
        if (!before && !after)
            return {};
        const Vec3 a = FromFloat(surface.position[before ? idx - step : idx]), b = FromFloat(surface.position[after ? idx + step : idx]);
        return (b - a) * (before && after ? 0.5 : 1.0);
    };
    auto sampled = [&](ExprContext& c, Val* lets, const Vec3& dx, const Vec3& dy) {
        const Vec3 centre = c.position;
        Texel sum{};
        const float share = 1.0f / (m.samples * m.samples);
        for (int j = 0; j < m.samples; ++j)
            for (int i = 0; i < m.samples; ++i) {
                c.position = centre + dx * ((i + 0.5) / m.samples - 0.5) + dy * ((j + 0.5) / m.samples - 0.5);
                evalLets(c, lets);
                const Texel t = shade(c, lets);
                for (int k = 0; k < 4; ++k)
                    sum.albedo[k] += share * t.albedo[k], sum.rough[k] += share * t.rough[k], sum.mask[k] += share * t.mask[k];
                sum.height += share * t.height;
            }
        c.position = centre;
        return sum;
    };
    base.sample = 1.0 / m.samples;
    // The placed maps' indices, to see where the placement changes a texel.
    std::vector<int> placedIndices;
    for (size_t i = 0; i < placedMap.size(); ++i)
        if (placedMap[i])
            placedIndices.push_back(static_cast<int>(i));

    std::vector<std::array<float, 4>> albedo(N), rough(N), mask(N);
    std::vector<float> height(hasHeight ? N : 0, 0.0f);
    std::vector<uint8_t> valid(N, 0);
    // split: the variant (placed, below the mask) where it differs, and the mask's placement
    std::vector<std::array<float, 4>> vAlbedo(split ? N : 0), vRough(split ? N : 0);
    std::vector<float> vHeight(split && hasHeight ? N : 0, 0.0f), placement(split && m.mask.on ? N : 0, 0.0f);
    std::vector<uint8_t> differs(split ? N : 0, 0);
    ParallelRows(H, [&](uint32_t y) {
        std::vector<Val> lets(m.letCount), neutralLets(split ? m.letCount : 0);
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
            Vec3 dx, dy;
            if (m.samples > 1)
                dx = across(idx, 1, x > 0, x + 1 < W), dy = across(idx, W, y > 0, y + 1 < H);
            auto texelOf = [&](ExprContext& at, Val* from) {
                return m.samples > 1 ? sampled(at, from, dx, dy) : shade(at, from);
            };
            if (split || m.samples == 1)
                evalLets(c, lets.data());
            if (!split) {
                const Texel t = texelOf(c, lets.data());
                albedo[idx] = t.albedo, rough[idx] = t.rough, mask[idx] = t.mask;
                if (hasHeight)
                    height[idx] = t.height;
                continue;
            }
            // the placement reaches this texel: the neutral lets apart (else they are the same, bit for bit)
            bool reached = false;
            for (int i : placedIndices)
                if (surface.maps[i].values[idx] != (*neutralOf[i])[idx]) {
                    reached = true;
                    break;
                }
            if (reached)
                evalLets(cn, neutralLets.data());
            else
                neutralLets = lets;
            const Texel ti = texelOf(cn, neutralLets.data());
            albedo[idx] = ti.albedo, rough[idx] = ti.rough, mask[idx] = ti.mask;
            if (hasHeight)
                height[idx] = ti.height;
            if (m.mask.on)
                placement[idx] = static_cast<float>(Clamp01(lets[m.mask.placement].v[0]));
            if (reached) {
                const Texel tf = texelOf(c, lets.data());
                vAlbedo[idx] = tf.albedo, vRough[idx] = tf.rough;
                if (hasHeight)
                    vHeight[idx] = tf.height;
                differs[idx] = 1;
            } else {
                vAlbedo[idx] = ti.albedo, vRough[idx] = ti.rough;
                if (hasHeight)
                    vHeight[idx] = ti.height;
            }
        }
    });

    timer.lap("material");
    // 7. The height's slopes as a normal: differences across each texel within
    //    its chart (one-sided at the chart's edge), in metres over the chart's
    //    texel size.
    auto normalOf = [&](const std::vector<float>& heights) {
        std::vector<std::array<float, 4>> normal(N);
        ParallelRows(H, [&](uint32_t y) {
            for (uint32_t x = 0; x < W; ++x) {
                const size_t idx = size_t(y) * W + x;
                const int32_t c = surface.chart[idx];
                if (c < 0)
                    continue;
                auto slope = [&](size_t before, bool hasBefore, size_t after, bool hasAfter) {
                    hasBefore = hasBefore && surface.chart[before] == c;
                    hasAfter = hasAfter && surface.chart[after] == c;
                    const double steps = (hasBefore ? 1 : 0) + (hasAfter ? 1 : 0);
                    if (steps == 0)
                        return 0.0;
                    const double a = hasBefore ? heights[before] : heights[idx], b = hasAfter ? heights[after] : heights[idx];
                    return (b - a) / (steps * surface.texel / atlas.charts[c].scale);
                };
                const double gx = slope(idx - 1, x > 0, idx + 1, x + 1 < W);
                const double gy = slope(idx - W, y > 0, idx + W, y + 1 < H);
                const Vec3 n = Normalised({-gx, -gy, 1});
                normal[idx] = {static_cast<float>(n.x * 0.5 + 0.5), static_cast<float>(n.y * 0.5 + 0.5),
                               static_cast<float>(n.z * 0.5 + 0.5), 1};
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

    auto toAlbedo = [&](const std::vector<std::array<float, 4>>& a) {
        Image img{W, H, std::vector<uint8_t>(N * 4)};
        ParallelBlocks(N, 16384, [&](size_t from, size_t to) {
            for (size_t i = from; i < to; ++i)
                for (int k = 0; k < 4; ++k)
                    img.rgba[i * 4 + k] = static_cast<uint8_t>(std::lround((k < 3 ? ToSrgb(a[i][k]) : Clamp01(a[i][k])) * 255));
        });
        return img;
    };
    auto toLinear = [&](const std::vector<std::array<float, 4>>& a) {
        Image img{W, H, std::vector<uint8_t>(N * 4)};
        ParallelBlocks(N, 65536, [&](size_t from, size_t to) {
            for (size_t i = from; i < to; ++i)
                for (int k = 0; k < 4; ++k)
                    img.rgba[i * 4 + k] = static_cast<uint8_t>(std::lround(Clamp01(a[i][k]) * 255));
        });
        return img;
    };
    Textures out;
    out.albedo = toAlbedo(albedo);
    out.masks = toLinear(mask);
    if (hasHeight)
        out.normal = toLinear(normal);
    // roughness and metalness at the albedo's size: thin chips along the
    // edges are a texel or two wide (R: 1 (255) without a detail layer)
    out.pbr = toLinear(rough);

    if (split) {
        // The variant, if any texel differs once in 8 bits.
        if (std::find(differs.begin(), differs.end(), 1) != differs.end()) {
            Fill(vAlbedo, valid, W, H);
            Fill(vRough, valid, W, H);
            Image va = toAlbedo(vAlbedo), vp = toLinear(vRough), vn;
            bool same = va.rgba == out.albedo.rgba && vp.rgba == out.pbr.rgba;
            if (hasHeight) {
                vn = toLinear(normalOf(vHeight));
                same = same && vn.rgba == out.normal.rgba;
            }
            if (!same) {
                out.variantAlbedo = std::move(va);
                out.variantPbr = std::move(vp);
                if (hasHeight)
                    out.variantNormal = std::move(vn);
            }
        }
        // The mask's placement at half the texels, chart by chart: a half texel is its 2 x 2 texels'
        // chart (most of them), the mean over those inside it; one with none takes its same-chart
        // neighbours' (so filtering inside a chart reads only that chart), the rest filled.
        if (m.mask.on && std::any_of(placement.begin(), placement.end(), [](float v) { return v * 255 >= 0.5f; })) {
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
                    double sum = 0;
                    int inside = 0;
                    for (uint32_t dy = 0; dy < 2; ++dy)
                        for (uint32_t dx = 0; dx < 2; ++dx) {
                            const uint32_t sx = x * 2 + dx, sy = y * 2 + dy;
                            const size_t j = size_t(sy) * W + sx;
                            if (sx < W && sy < H && surface.chart[j] == best && surface.dist[j] < kInside)
                                sum += placement[j], ++inside;
                        }
                    if (inside) {
                        half[h] = static_cast<float>(sum / inside);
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
                        double sum = 0;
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
                            half[h] = static_cast<float>(sum / n);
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
            out.placementMask = {W2, H2, std::vector<uint8_t>(N2 * 4)};
            bool any = false;
            for (size_t i = 0; i < N2; ++i)
                for (int k = 0; k < 4; ++k) {
                    out.placementMask.rgba[i * 4 + k] = static_cast<uint8_t>(std::lround(Clamp01(grey[i][k]) * 255));
                    any = any || (k == 0 && out.placementMask.rgba[i * 4] != 0);
                }
            if (!any)
                out.placementMask = {};   // (the mean of a few faint texels: none at half size)
        }
    }
    timer.lap("normal + 8-bit");
    return out;
}

} // namespace patina
