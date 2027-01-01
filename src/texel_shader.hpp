#pragma once

// A material worked out at one texel on the processor: its lets, then its layers from the bottom to the top.

#include "bands.hpp"
#include "material_impl.hpp"
#include "surface.hpp"

#include <array>
#include <vector>

namespace patina::detail {

// What of a material a bake draws; the rest is the renderer's to draw at runtime.
struct DrawnParts {
    // With the runtime detail layers: they paint only their height, and their fields go to the pbr texture's R and A (0.5 +
    // field - at, the layer above 0.5 once the renderer adds the noise; raised to what they cover whatever the noise).
    bool detailed = false;
    // With the fine detail: its lets take their baked values, and its amount goes to the pbr texture's R.
    bool fine = false;
    // Without the placement mask's layer; its noise goes to the albedo's alpha.
    bool masked = false;
    bool height = false;
    bool extra = false;   // a film's or a growth's two channels
    bool light = false;   // the light let through
    bool secondLook() const { return extra || light; }   // either: they share an image until the end
};
DrawnParts DrawnPartsOf(const Material::Impl& material, const Look& look, const BakeOptions& options);

struct TexelLook {
    std::array<float, 4> albedo, pbr, masks, extra;   // (extra: a film's or a growth's two, then the light let through scattered and straight)
    float height = 0;
};

// Which of a material's lets are read (by index): `exprs` theirs, `values` the let values that the rest reads.
std::vector<char> LetsRead(const Material::Impl& material, const std::vector<const Expr*>& exprs, const std::vector<int>& values);

class TexelShader {
public:
    TexelShader(const Material::Impl& material, const std::vector<Val>& params, const SurfaceMaps& surface, const DrawnParts& parts);

    using Step = std::array<float, 3>;
    // How far the next texel is on the solid, along the atlas's x and y (0: it has none beside it in its chart).
    struct Steps {
        Step dx{}, dy{};
    };
    Steps stepsAt(uint32_t x, uint32_t y) const;

    // The texel c.index over its bands (bands.glsl), at the material's samples in each, averaged. `lets`: room for its
    // lets. `placement`, if given: the placement mask's let.
    TexelLook shade(ExprContext& c, Val* lets, const Steps& along, float* placement) const;

    // The maps that what is drawn reads (again and again, some of them).
    const std::vector<int>& mapsRead() const { return m_mapsRead; }

private:
    const Material::Impl& m_material;
    const SurfaceMaps& m_surface;
    DrawnParts m_parts;
    // The material's, for this bake: what hangs on the parameters alone is worked out once, into m_known (the parameters first).
    std::vector<Val> m_known;
    std::vector<Expr> m_letExprs;   // (or their baked values)
    std::vector<size_t> m_letsRead;   // the ones that something drawn reads: no others are worked out
    std::vector<int> m_mapsRead;
    std::vector<Material::Impl::Layer> m_layers;
    std::vector<Material::Impl::DetailLayer> m_detailLayers;
    Expr m_fineAmount;
    std::vector<char> m_left, m_onlyHeight;   // of each layer
    float m_extraLeast = 0, m_extraMost = 1;

    void evalLets(const ExprContext& c, Val* lets) const;
    TexelLook atPoint(ExprContext& c, const Val* lets) const;
    void putOver(const Val* there, float much, Val* look) const;
    Step across(size_t idx, size_t step, bool hasBefore, bool hasAfter) const;
};

} // namespace patina::detail
