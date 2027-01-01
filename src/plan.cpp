#include "plan.hpp"

#include "surface.hpp"

#include <algorithm>

namespace patina::detail {

namespace {
constexpr int kMeasuredRound = 4;   // the first of kSurfaceMaps
}

BakePlan PlanOf(const Material::Impl& m, const BakeOptions& options, bool contacts, float texel) {
    BakePlan plan;
    plan.banded = EdgeReach(texel).share < 1;
    for (const char* map : kSurfaceMaps)
        plan.maps.push_back(map);
    const int contact = static_cast<int>(plan.maps.size()) - 1;
    plan.stages.push_back({.kind = PlannedStage::Edges, .name = "edges", .map = 0, .maps = 2});
    plan.stages.push_back({.kind = PlannedStage::BroadEdges, .name = "broad edges", .map = 2});
    plan.stages.push_back({.kind = PlannedStage::Enclosure, .name = "enclosure", .map = 3});
    plan.stages.push_back({.kind = PlannedStage::Contact, .name = "contact", .map = contact, .left = !contacts,
                           .neutral = options.split ? PlannedStage::Zero : PlannedStage::Same});
    plan.neutral.assign(plan.maps.size(), PlannedStage::Same);
    plan.neutral[contact] = plan.stages.back().neutral;

    for (const Material::Impl::Generator& g : m.generators) {
        PlannedStage s;
        s.generator = &g;
        s.name = std::string("gen:") + NameOf(g.type) + ":" + g.name;
        s.map = static_cast<int>(plan.maps.size());
        s.maps = SecondMap(NameOf(g.type)) ? 2 : 1;
        const bool readsTileUp = options.tile.hasUp && g.type == GeneratorType::Facing && (g.direction == "up" || g.direction == "rain");
        s.placed = Material::Impl::Placed(g) && !readsTileUp;
        const bool drawsOver = g.type == GeneratorType::Scratches || g.type == GeneratorType::Flecks || g.type == GeneratorType::Blur || g.type == GeneratorType::Flow || g.type == GeneratorType::Branches;
        if (drawsOver) {
            std::vector<int> lets;
            g.density.references(s.reads, lets);
            for (const auto* more : {&g.imperfections, &g.growth})
                if (*more)
                    (*more)->references(s.reads, lets);
            if (plan.banded)
                for (int i = 0; i < kMeasuredRound; ++i)
                    s.reads.push_back(i);
            std::sort(s.reads.begin(), s.reads.end());
            s.reads.erase(std::unique(s.reads.begin(), s.reads.end()), s.reads.end());
        }
        const bool readsPlaced = std::any_of(s.reads.begin(), s.reads.end(), [&](int i) { return plan.neutral[i] != PlannedStage::Same; });
        // (neutral: the placement's generators stay 0; flecks keep their pattern, unsmeared)
        s.left = options.intrinsic && s.placed && g.type != GeneratorType::Flecks;
        if (options.split && (s.placed || readsPlaced))
            s.neutral = g.type == GeneratorType::Flecks || (drawsOver && !s.placed) ? PlannedStage::Again : PlannedStage::Zero;
        plan.maps.push_back(g.name);
        if (const char* second = SecondMap(NameOf(g.type)))
            plan.maps.push_back(g.name + second);
        plan.neutral.resize(plan.maps.size(), s.neutral);
        plan.stages.push_back(std::move(s));
    }
    return plan;
}

std::vector<char> BakePlan::here(const std::function<bool(const PlannedStage&)>& there) const {
    std::vector<char> out(stages.size(), 0), needed(maps.size(), 0);
    for (size_t i = stages.size(); i-- > 0;) {
        const PlannedStage& s = stages[i];
        out[i] = !s.left && (!there(s) || std::any_of(needed.begin() + s.map, needed.begin() + s.map + s.maps, [](char n) { return n != 0; }));
        if (out[i])
            for (int r : s.reads)
                needed[r] = 1;
    }
    return out;
}

std::vector<char> BakePlan::read(const std::vector<int>& read) const {
    std::vector<char> out(stages.size(), 0), needed(maps.size(), 0);
    for (const int i : read)
        needed[i] = 1;
    if (banded)
        std::fill_n(needed.begin(), kMeasuredRound, char(1));
    for (size_t i = stages.size(); i-- > 0;) {
        const PlannedStage& s = stages[i];
        out[i] = std::any_of(needed.begin() + s.map, needed.begin() + s.map + s.maps, [](char n) { return n != 0; });
        if (out[i])
            for (int r : s.reads)
                needed[r] = 1;
    }
    return out;
}

} // namespace patina::detail
