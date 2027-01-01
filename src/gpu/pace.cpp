#include "pace.hpp"

#include <algorithm>
#include <cmath>

namespace patina::gpu {

namespace {

constexpr double kItemsToKnow = 20000;   // once so many were timed a stage is known, however many there are to do
constexpr double kTimesAsMany = 8;       // and with fewer, up to so many times as many
constexpr double kInHand = 1.25;
constexpr double kStartsInWave = 8;   // at full speed: the starts cost a ninth at most
constexpr double kLeastWaveNs = 10e6;
constexpr double kGuessAtPace = 4;    // a stage not yet timed may take so much longer than thought

} // namespace

Pace s_pace;

Cut CutOf(const Cost& cost, double submissionNs) {
    const double wave = submissionNs > 0 ? std::max(submissionNs - cost.startNs, cost.startNs)
                                         : std::clamp(kStartsInWave * cost.startNs, kLeastWaveNs, kFullSpeedSubmissionNs);
    return {cost.known ? wave : std::min(kGuessedDispatchNs, wave), wave};   // (a guess may be far too short)
}

Cost Pace::cost(const std::string& stage, double items, double firstItems) {
    const double guess = kGuessedDispatchNs / firstItems * (submissionNs > 0 ? kGuessAtPace : 1);
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto at = m_stages.find(stage);
    if (at == m_stages.end())
        return {0, guess, false};
    const Stage& s = at->second;
    // (a few items tell how long a wave is at least, not how long many take)
    if (s.mostItems < kItemsToKnow && items > kTimesAsMany * s.mostItems)
        return {kInHand * s.startNs, guess, false};
    return {kInHand * s.startNs, std::max(0.02, kInHand * s.itemNs), true};
}

// The waves of each length took what the middle one of them did: another program's turn on the card, which a wave's time
// holds too, is only in some of them.
void Pace::learn(const std::string& stage, const std::vector<Wave>& waves) {
    std::map<int, std::vector<Wave>> byLength;
    double all = 0;
    for (const Wave& w : waves)
        if (w.items > 0)
            byLength[std::ilogb(w.items)].push_back(w), all += w.items;
    if (byLength.empty())
        return;
    std::lock_guard<std::mutex> lock(m_mutex);
    Stage& s = m_stages[stage];
    s.mostItems = std::max(s.mostItems, all);
    for (auto& [length, seen] : s.seen)
        seen.weight = std::max(1.0 / 64, seen.weight / 2);
    for (auto& [length, these] : byLength) {
        std::sort(these.begin(), these.end(), [](const Wave& a, const Wave& b) { return a.ns * b.items < b.ns * a.items; });
        const Wave& middle = these[these.size() / 2];
        const auto [at, added] = s.seen.try_emplace(length, Seen{middle.items, middle.ns, 1});
        if (!added)   // (a time may hold a wait for a frame: longer, never shorter)
            at->second = {middle.items, std::min(middle.ns, 2 * at->second.ns * std::max(1.0, middle.items / at->second.items)), 1};
    }
    s.fit();
}

// The line through them, each's distance from it as a part of its time.
void Pace::Stage::fit() {
    const Seen& longest = seen.rbegin()->second;
    if (seen.size() == 1) {   // (either may be all of it)
        startNs = longest.ns / 2, itemNs = longest.ns / 2 / longest.items;
        return;
    }
    double w = 0, n = 0, nn = 0, t = 0, nt = 0;
    for (const auto& [length, s] : seen) {
        const double each = s.weight / (s.ns * s.ns + 1);
        w += each, n += each * s.items, nn += each * s.items * s.items, t += each * s.ns, nt += each * s.items * s.ns;
    }
    const double apart = w * nn - n * n;
    // (that none of the longest wave's time was its items' is never certain: longer ones may be another matter)
    itemNs = std::max(apart > 1e-9 * w * nn ? (w * nt - n * t) / apart : 0, longest.ns / 4 / longest.items);
    startNs = (t - itemNs * n) / w;
    if (startNs < 0)
        startNs = 0, itemNs = nt / nn;
}

uint32_t Pace::groups(double most, double least) const {
    return fixedGroups ? fixedGroups.load() : static_cast<uint32_t>(std::clamp(most, least, 65535.0));
}

} // namespace patina::gpu
