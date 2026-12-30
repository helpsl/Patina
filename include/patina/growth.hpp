#pragma once

// What grows on a surface: mould, frost, limescale, moss. A growth is not a material but a definition of its own (JSON, as
// materials/library/growths has them), put over any material: its maps, values and one layer are added after the material's,
// under names of their own. How far it has got, and where it starts, it works out from the conditions the part is in; with
// none given nothing grows. The README's "Growths" has the format.

#include <string>
#include <vector>

namespace patina {

// A condition, and what it is where nobody says.
struct Condition {
    const char *name, *description;
    double standard, least, most;
};
const std::vector<Condition>& Conditions();

struct GrowthRequest {
    std::string definition;   // the growth's JSON
    std::string settings;     // a JSON object: its parameters' values, and "amount" (0 to 1) in place of what the conditions make of it
};

// What a renderer needs to draw a growth baked by itself: with t the image's R (patina.h's PATINA_GROWTH) and a the amount,
// it covers smoothstep(t, t + soft, a).
struct GrowthLook {
    double amount = 0;        // as the conditions have it now
    double soft = 0.05;
    double thickest = 0;      // metres, where the image's G is 1
};

// The material's JSON with the growths on it, one over the other. `conditions`: a JSON object ("": none given): a number for
// each of Conditions(), and "spots", places where some differ: [{"at": [x, y, z], "radius": metres, NAME: value, ...}], in the
// frame the part is baked in. `alone`: the last growth by itself, over all the rest, as an "arrival" material: its look
// everywhere, when it arrives and how thick it gets; `look`, if given, is what draws it. Throws std::runtime_error.
std::string WithGrowths(const std::string& material, const std::vector<GrowthRequest>& growths, const std::string& conditions,
                        bool alone = false, GrowthLook* look = nullptr);

} // namespace patina
