#pragma once

// How long each stage of a bake takes on this device, from the bakes before, and what its dispatches may cover. Knows nothing of
// Vulkan: tests/test_pace.cpp tries it on cards made up.

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace patina::gpu {

constexpr double kFirstDispatchItems = 131072;   // of a stage not yet timed
constexpr double kGuessedDispatchNs = 1.5e6;     // what that many are taken to take
constexpr double kFullSpeedSubmissionNs = 100e6;

// Dispatches with nothing to wait for between them (a wave) take the time of their slowest item, however few there are, and
// then so much an item. Without the first, a stage whose slowest item is long looks the slower the finer it is cut, and is cut
// finer for it.
struct Cost {
    double startNs = 0, itemNs = 0;
    bool known = false;   // false: a guess
    double of(double items) const { return startNs + items * itemNs; }
};

// What a stage's work, the start of its waves left out, is cut into: a dispatch, and a wave.
struct Cut {
    double dispatchNs, waveNs;
};
// submissionNs: the host's pace (0: full speed). A wave is one dispatch: a frame beside the bake gets its turn between
// submissions, so shorter ones would do it no good, and a driver may have each wait for the one before. At full speed a wave is
// long enough that its start is little beside it. At a pace it fits a submission with its start; where that is most of it, or
// more than it, a submission is twice the start: shorter ones would do next to nothing each.
Cut CutOf(const Cost& cost, double submissionNs);

class Pace {
public:
    std::atomic<uint32_t> fixedGroups = 0;     // for the tests: a dispatch's groups, whatever the pace (0: by the pace)
    std::atomic<double> addedStartNs = 0;      // for the tests: waves are learned as if each took so much longer to start
    std::atomic<double> lastNs = 0;            // for the tests: all the waves of the last bake
    std::atomic<double> submissionNs = 0;      // the longest a submission may be (0: kFullSpeedSubmissionNs)

    // `items`: how many there are to do. `firstItems`: how many a dispatch of a stage not yet timed may have.
    Cost cost(const std::string& stage, double items, double firstItems);
    struct Wave {
        double items, ns;
    };
    // A stage's waves in one bake.
    void learn(const std::string& stage, const std::vector<Wave>& waves);
    // How many groups (or rows of them) a dispatch gets.
    uint32_t groups(double most, double least) const;

private:
    // Waves of about one length: the last bake's that had some, and how much they count beside those of other lengths.
    struct Seen {
        double items, ns, weight;
    };
    struct Stage {
        std::map<int, Seen> seen;   // by the length's power of two
        double startNs = 0, itemNs = 0, mostItems = 0;
        void fit();
    };
    std::mutex m_mutex;
    std::map<std::string, Stage> m_stages;
};
extern Pace s_pace;

} // namespace patina::gpu
