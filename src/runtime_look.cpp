// What a renderer draws itself over a baked part: a material's placement mask, detail and film as numbers, and the detail's
// tiling textures.

#include "bake_inputs.hpp"
#include "detail.hpp"

namespace patina {

using namespace detail;

MaskLook GetMaskLook(const Look& look) {
    const Material::Impl& m = MaterialOf(look);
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
    const Material::Impl& m = MaterialOf(look);
    DetailLook out;
    if (m.detailLayers.empty() && !m.fineDetail.on)
        return out;
    const std::vector<Val> params = ParamsOf(m, look);
    ExprContext c;
    c.params = params.data();
    if (m.fineDetail.on) {
        const Material::Impl::FineDetail& f = m.fineDetail;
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
        o.scratchTransmission = Clamp01(f.scratchTransmission.eval(c).v[0]), o.scratchHaze = Clamp01(f.scratchHaze.eval(c).v[0]);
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

FilmLook GetFilmLook(const Look& look) {
    const Material::Impl& m = MaterialOf(look);
    if (m.extra.what != Material::Impl::SecondLook::Film)
        return {};
    const std::vector<Val> params = ParamsOf(m, look);
    return {true, detail::OfParams(m.extra.index, params), detail::OfParams(m.extra.least, params), detail::OfParams(m.extra.most, params)};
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

} // namespace patina
