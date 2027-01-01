// How a bake's stages are cut (src/gpu/pace.hpp), on cards made up: a stage whose slowest item is long isn't cut finer and finer, and
// a submission is as long as the host asks for where that can be. And its memory in blocks (src/gpu/blocks.hpp).

#include "gpu/blocks.hpp"
#include "gpu/pace.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

using namespace patina::gpu;

namespace {

int g_failures = 0;
#define CHECK(x) do { if (!(x)) std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x), ++g_failures; } while (0)

using Card = std::function<double(double)>;   // how long a wave of so many items takes, ns
struct Run {
    double ns = 0, longest = 0;
    size_t waves = 0;
};
// A stage of `items` as Recording cuts it: dispatches into waves, each wave timed.
Run Bake(Pace& pace, const std::string& stage, double items, const Card& card) {
    const double submission = pace.submissionNs;
    const Cost cost = pace.cost(stage, items, kFirstDispatchItems);
    const Cut cut = CutOf(cost, submission);
    Run out;
    std::vector<Pace::Wave> waves;
    bool first = !cost.known;
    for (double left = items; left > 0;) {
        double wave = 0;
        do {
            const double dispatch = std::min(left, std::max(64.0, std::floor(cut.dispatchNs / cost.itemNs / (first ? 8 : 1))));
            if (wave > 0 && (wave + dispatch) * cost.itemNs > cut.waveNs)
                break;
            wave += dispatch, left -= dispatch;
        } while (left > 0 && !first);
        first = false;
        const double ns = card(wave);
        waves.push_back({wave, ns});
        out.ns += ns, out.longest = std::max(out.longest, ns), ++out.waves;
    }
    pace.learn(stage, waves);
    return out;
}

} // namespace

int main() {
    struct Made {
        const char* name;
        Card card;
        double startNs;
    };
    const auto line = [](double start, double item) { return [=](double n) { return start + n * item; }; };
    // (as wide as `wide` items: fewer take no less)
    const auto wide = [](double start, double item, double width) { return [=](double n) { return start + std::max(0.0, n - width) * item; }; };
    const Made cards[] = {
        {"no start", line(0, 0.5), 0},
        {"a short start", line(0.2e6, 0.3), 0.2e6},
        {"a long start", line(15e6, 0.05), 15e6},
        {"a long start, wide", wide(15e6, 0.1, 200000), 15e6},
        {"slow items", line(0.1e6, 60), 0.1e6},
    };
    for (const Made& made : cards)
        for (const double items : {12000.0, 30000.0, 244224.0, 1034880.0, 16777216.0}) {
            // No bake takes longer than the first, unless it is within twice what one wave of the whole stage takes.
            Pace pace;
            double firstNs = 0;
            const double whole = made.card(items);
            for (int k = 0; k < 12; ++k) {
                const Run r = Bake(pace, "stage", items, made.card);
                if (!k)
                    firstNs = r.ns;
                if (!(r.ns < std::max(2 * whole + 1e6, 1.05 * firstNs)))
                    std::fprintf(stderr, "%s, %.0f items, bake %d: %.1f ms in %zu waves, whole %.1f\n", made.name, items, k + 1, r.ns * 1e-6, r.waves, whole * 1e-6), ++g_failures;
                if (k)
                    CHECK(r.longest < 2.5 * kFullSpeedSubmissionNs);
            }
            // At a pace: no longer than it, or than twice what a wave takes to start; and the time all of it takes stays within reason.
            for (const double submission : {1e6, 4e6}) {
                pace.submissionNs = submission;
                for (int k = 0; k < 6; ++k) {
                    const Run r = Bake(pace, "stage", items, made.card);
                    if (!(r.longest <= 1.1 * std::max(submission, 2.6 * made.startNs)))
                        std::fprintf(stderr, "%s, %.0f items, pace %.0f ms: %.2f ms\n", made.name, items, submission * 1e-6, r.longest * 1e-6), ++g_failures;
                }
                pace.submissionNs = 0;
            }
        }
    // Another program's turns, in some of the waves, aren't taken for the stage's own time.
    {
        Pace pace;
        int turn = 0;
        const Card beside = [&](double n) { return 0.2e6 + n * 0.5 + (++turn % 4 ? 0 : 8e6); };
        double first = 0;
        for (int k = 0; k < 12; ++k) {
            const Run r = Bake(pace, "stage", 4e6, beside);
            if (!k)
                first = r.ns;
            CHECK(r.ns < 2 * first);
        }
    }
    // Few items tell nothing of many.
    {
        Pace pace;
        pace.learn("stage", {{10, 1e6}});
        CHECK(!pace.cost("stage", 1e6, kFirstDispatchItems).known && pace.cost("stage", 1e6, kFirstDispatchItems).itemNs < 20);
    }
    // Memory in blocks: what parts ask for has room in the blocks there are and those added, no two pieces share any of it, and
    // little is lost at the blocks' ends.
    {
        uint64_t random = 1;
        const auto next = [&](uint64_t most) {
            random = random * 6364136223846793005u + 1442695040888963407u;
            return (random >> 33) % most;
        };
        std::vector<uint64_t> have;
        for (int part = 0; part < 200; ++part) {
            const uint64_t texels = 1 + next(4000000);
            Blocks dry({}, 32 << 20);
            uint64_t used = 0, most = 0;
            const auto ask = [&](Blocks& b, auto&& took) {
                std::vector<std::pair<uint64_t, uint64_t>> marks;   // the mark, and what was taken before it
                uint64_t pieces = 0;
                for (int k = 0; k < 20; ++k) {
                    const uint64_t bytes = texels * (4 + 4 * (k * 7 % 4));
                    took(b.take(bytes, k % 5 ? 16 : 256), bytes, k % 5 ? 16 : 256), ++pieces;
                    if (k % 6 == 2)
                        marks.push_back({b.mark(), pieces});
                    if (k % 6 == 5)
                        b.freeSince(marks.back().first), pieces = marks.back().second, took(Place{~0u, pieces}, 0, 1);
                }
            };
            std::vector<uint64_t> sizes;
            const auto sum = [&] {
                uint64_t all = 0;
                for (const uint64_t s : sizes)
                    all += s;
                return all;
            };
            ask(dry, [&](Place at, uint64_t bytes, uint64_t) {
                if (at.block == ~0u)
                    sizes.resize(at.offset);
                else
                    sizes.push_back(bytes);
                most = std::max(most, used = sum());
            });
            for (const uint64_t more : Blocks::Missing(dry.asked(), have, 32 << 20))
                have.push_back(more);
            CHECK(Blocks::Missing(dry.asked(), have, 32 << 20).empty());
            Blocks real(have, 0);
            struct Piece {
                Place at;
                uint64_t bytes;
            };
            std::vector<Piece> taken;
            ask(real, [&](Place at, uint64_t bytes, uint64_t align) {
                if (at.block == ~0u)
                    return taken.resize(at.offset);
                CHECK(at.block < have.size() && at.offset + bytes <= have[at.block] && at.offset % align == 0);
                for (const Piece& p : taken)
                    CHECK(p.at.block != at.block || p.at.offset + p.bytes <= at.offset || at.offset + bytes <= p.at.offset);
                taken.push_back({at, bytes});
            });
            uint64_t fresh = 0;
            for (const uint64_t s : dry.sizes())
                fresh += s;
            if (!(fresh <= most * 1.25 + (40 << 20)))
                std::fprintf(stderr, "%llu texels: %llu MB for %llu\n", (unsigned long long)texels, (unsigned long long)(fresh >> 20), (unsigned long long)(most >> 20)), ++g_failures;
        }
    }
    if (g_failures)
        return std::fprintf(stderr, "%d check(s) failed\n", g_failures), 1;
    std::printf("All cards are cut well, and all parts have room\n");
}
