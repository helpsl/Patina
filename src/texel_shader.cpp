#include "texel_shader.hpp"

#include "detail.hpp"

namespace patina::detail {

DrawnParts DrawnPartsOf(const Material::Impl& m, const Look& look, const BakeOptions& options) {
    const bool fine = look.detail && m.fineDetail.on;
    return {.detailed = look.detail && !m.detailLayers.empty(),
            .fine = fine,
            .masked = (options.split || options.intrinsic) && m.mask.on,
            .height = m.hasHeight && !(fine && !m.fineDetail.normals),
            .extra = m.extra.what != Material::Impl::SecondLook::None,
            .light = look.transmission};
}

TexelShader::TexelShader(const Material::Impl& m, const std::vector<Val>& params, const SurfaceMaps& surface, const DrawnParts& parts)
  : m_material(m), m_surface(surface), m_parts(parts), m_left(m.layers.size(), 0), m_onlyHeight(m.layers.size(), 0) {
    for (const Material::Impl::Let& let : m.lets)
        m_letExprs.push_back(&let.expr);
    if (parts.fine)
        for (const auto& [let, e] : m.fineDetail.bakedValues)
            m_letExprs[let] = &e;
    if (parts.detailed)
        for (const Material::Impl::DetailLayer& d : m.detailLayers)
            m_onlyHeight[d.layer] = 1;
    if (parts.masked)
        m_left[m.mask.layer] = 1;
    if (parts.extra)
        m_extraLeast = OfParams(m.extra.least, params), m_extraMost = OfParams(m.extra.most, params);
}

TexelShader::Step TexelShader::across(size_t idx, size_t step, bool hasBefore, bool hasAfter) const {
    const int32_t chart = m_surface.chart[idx];
    const bool before = hasBefore && m_surface.chart[idx - step] == chart, after = hasAfter && m_surface.chart[idx + step] == chart;
    if (!before && !after)
        return {};
    const Step &a = m_surface.position[before ? idx - step : idx], &b = m_surface.position[after ? idx + step : idx];
    const float share = before && after ? 0.5f : 1.0f;
    return {(b[0] - a[0]) * share, (b[1] - a[1]) * share, (b[2] - a[2]) * share};
}

TexelShader::Steps TexelShader::stepsAt(uint32_t x, uint32_t y) const {
    if (m_material.samples <= 1 && !(m_surface.wide[0] < 1))
        return {};   // (one point a texel: not asked for)
    const uint32_t W = m_surface.width, H = m_surface.height;
    const size_t idx = size_t(y) * W + x;
    return {across(idx, 1, x > 0, x + 1 < W), across(idx, W, y > 0, y + 1 < H)};
}

void TexelShader::evalLets(const ExprContext& c, Val* lets) const {
    ExprContext cc = c;
    cc.lets = lets;
    for (size_t li = 0; li < m_material.lets.size(); ++li) {
        const Material::Impl::Let& let = m_material.lets[li];
        const Val v = m_letExprs[li]->eval(cc);
        if (let.count == 2) {
            lets[let.first] = Val{{v.v[0], 0, 0}, 1};
            lets[let.first + 1] = Val{{v.v[1], 0, 0}, 1};
        } else {
            lets[let.first] = v;
        }
    }
}

// A look over what was there, as far as `much`: it lies on it, and the light that comes through goes through both.
void TexelShader::putOver(const Val* there, float much, Val* look) const {
    look[Material::Impl::Transmission].v[0] *= there[Material::Impl::Transmission].v[0];
    look[Material::Impl::Haze].v[0] = std::max(look[Material::Impl::Haze].v[0], there[Material::Impl::Haze].v[0]);
    for (int channel = 0; channel < Material::Impl::kChannels; ++channel)
        for (int k = 0; k < look[channel].n; ++k) {
            const float below = there[channel].v[k];
            look[channel].v[k] = channel == Material::Impl::Height ? below + look[channel].v[k] * much : shared::Mix(below, look[channel].v[k], much);
        }
}

TexelLook TexelShader::atPoint(ExprContext& c, const Val* lets) const {
    TexelLook t{};
    c.lets = lets;
    Val channel[Material::Impl::kChannels] = {Val{{0, 0, 0}, 3}, Val{{1, 0, 0}, 1}, Val{{0, 0, 0}, 1},
                                              Val{{0, 0, 0}, 1}, Val{{0, 0, 0}, 1}, Val{{m_extraLeast, 0, 0}, 1},
                                              Val{{1, 0, 0}, 1}, Val{{0, 0, 0}, 1}};
    Val under[4], there[Material::Impl::kLooksInLooks][Material::Impl::kChannels];   // (there: what each look being painted goes over)
    int looks = 0;
    Val nothing[Material::Impl::kChannels];
    std::copy(channel, channel + Material::Impl::kChannels, nothing);
    c.under = under;
    for (size_t li = 0; li < m_material.layers.size(); ++li) {
        if (m_left[li])
            continue;
        if (m_material.layers[li].fresh) {
            std::copy(channel, channel + Material::Impl::kChannels, there[looks++]);
            std::copy(nothing, nothing + Material::Impl::kChannels, channel);
        }
        if (m_material.readsUnder)
            std::copy(channel, channel + 4, under);
        for (const Material::Impl::Op& op : m_material.layers[li].ops) {
            if ((m_onlyHeight[li] && op.channel != Material::Impl::Height) || (!m_parts.light && Material::Impl::OfLight(op.channel)))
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
        if (m_material.layers[li].puts)
            putOver(there[--looks], shared::Clamp01(m_material.layers[li].over.eval(c).v[0]), channel);
    }
    c.under = nullptr;
    for (int k = 0; k < 3; ++k)
        t.masks[k] = m_material.debug[k] < 0 ? 0.0f : lets[m_material.debug[k]].v[0];
    t.masks[3] = 1;
    const Val& a = channel[Material::Impl::Albedo];
    const float alpha = m_parts.masked ? shared::Clamp01(lets[m_material.mask.noise].v[0] / static_cast<float>(m_material.mask.noiseMax)) : 1.0f;
    t.albedo = {a.v[0], a.v[1], a.v[2], alpha};
    t.pbr = {1, channel[Material::Impl::Roughness].v[0], channel[Material::Impl::Metalness].v[0], 1};
    if (m_parts.detailed)
        for (size_t k = 0; k < m_material.detailLayers.size(); ++k) {
            const Material::Impl::DetailLayer& d = m_material.detailLayers[k];
            const float f = shared::Clamp01(0.5f + d.field.eval(c).v[0] - static_cast<float>(d.at));
            t.pbr[k == 0 ? 0 : 3] = std::max(f, shared::Clamp01(d.bakedMask.eval(c).v[0]));
        }
    if (m_parts.fine)
        t.pbr[0] = shared::Clamp01(m_material.fineDetail.amount.eval(c).v[0]);
    t.extra = {0, 0, 0, 1};
    if (m_parts.light) {
        const float through = shared::Clamp01(channel[Material::Impl::Transmission].v[0]), haze = shared::Clamp01(channel[Material::Impl::Haze].v[0]);
        t.extra[2] = through * haze, t.extra[3] = through * (1 - haze);
    }
    if (m_parts.extra) {
        t.extra[0] = shared::Clamp01(channel[Material::Impl::Extra].v[0]);
        t.extra[1] = shared::Clamp01(shared::Div(channel[Material::Impl::ExtraDepth].v[0] - m_extraLeast, m_extraMost - m_extraLeast));
    }
    if (m_parts.height)
        t.height = channel[Material::Impl::Height].v[0];
    return t;
}

TexelLook TexelShader::shade(ExprContext& c, Val* lets, const Steps& along, float* placement) const {
    const Step& centre = m_surface.position[c.index];
    TexelLook sum{};
    if (placement)
        *placement = 0;
    EachBand(c, [&](float part) {
        shared::Bands of{c};
        const int samples = of.BandPoints(c.band, m_material.samples);
        c.samples = samples, c.point = of.BandWhole(c.band);
        if (placement || samples == 1)
            evalLets(c, lets);
        if (placement)
            *placement += part * lets[m_material.mask.placement].v[0];
        const float share = part / static_cast<float>(samples * samples);
        for (int j = 0; j < samples; ++j)
            for (int i = 0; i < samples; ++i) {
                if (samples > 1) {
                    const float n = static_cast<float>(samples), u = (i + 0.5f) / n - 0.5f, v = (j + 0.5f) / n - 0.5f;
                    c.position = {centre[0] + along.dx[0] * u + along.dy[0] * v, centre[1] + along.dx[1] * u + along.dy[1] * v, centre[2] + along.dx[2] * u + along.dy[2] * v};
                    evalLets(c, lets);
                }
                const TexelLook t = atPoint(c, lets);
                for (int k = 0; k < 4; ++k)
                    sum.albedo[k] += share * t.albedo[k], sum.pbr[k] += share * t.pbr[k], sum.masks[k] += share * t.masks[k], sum.extra[k] += share * t.extra[k];
                sum.height += share * t.height;
            }
        c.position = FromFloat(centre), c.samples = m_material.samples, c.point = false;
    });
    return sum;
}

} // namespace patina::detail
