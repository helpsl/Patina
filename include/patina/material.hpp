#pragma once

// A smart material: how a surface looks, written as data (JSON) over the maps
// the bake measures on the solid -- convex, crease, broadConvex, occlusion,
// contact -- and the maps generators draw (scratches; exposure toward the
// sky, the rain, the sun or all round; facing; flow: water running down;
// flecks; blur). A material names its
// parameters (a part's settings override them), works out values from the maps
// with `let`, then paints layers bottom to top, each blending its colour,
// roughness, metalness and height (metres, raised positive: it becomes a
// normal map) over what is below through a mask. See
// materials/worn_paint.json and the README.

#include <memory>
#include <string>
#include <vector>

namespace patina {

class Material {
public:
    // Throw std::runtime_error naming the problem.
    static Material Parse(const std::string& json);
    static Material Load(const std::string& path);
    // Those built into the library (materials/*.json), by name; nullptr if none.
    static const Material* Builtin(const std::string& name);
    static std::vector<std::string> Builtins();

    struct Param {
        std::string name;
        std::vector<double> value; // a number (1) or a colour (3, linear)
    };
    const std::string& name() const;
    const std::vector<Param>& params() const;
    // How far its generators' rays look (metres; exposure, and flow's drips
    // falling); 0 if it casts none.
    float reach() const;

    struct Impl;
    const Impl& impl() const { return *m_impl; }
    static Material Of(std::shared_ptr<const Impl> impl);   // (one made of another's)

private:
    std::shared_ptr<const Impl> m_impl;
};

} // namespace patina
