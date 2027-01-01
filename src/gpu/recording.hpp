#pragma once

// A bake written into command buffers, and how long its dispatches may be.

#include "blocks.hpp"
#include "device.hpp"
#include "pace.hpp"
#include "part_data.hpp"
#include "shaders.hpp"

#include <algorithm>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace patina::gpu {

// One command buffer for each submission: as long as the host's pace has them, or, without one, long enough to lose nothing
// between them and short enough that none is near the time a bake is given, or a driver gives. With no slot it is a dry run, which
// only finds how much memory the bake takes: the same code runs twice. (So nothing it asks memory for may hang on the pace.)
class Recording {
public:
    Recording(Device& device, Slot* slot);
    ~Recording();
    Recording(const Recording&) = delete;

    bool dry() const { return !m_slot; }
    uint64_t uploadSize = 0;
    // What a dry run found: what there is to have room for (`uploadBytes`: how much it uploads, which it was not told at first).
    Needs needs();

    // ---- Memory: each gives an address for the shaders.
    uint64_t memory(uint64_t bytes, uint64_t align = 16);
    // Memory taken after a mark is free again, for what is recorded later, once it is given back.
    uint64_t mark() { return m_memory.mark(); }
    void freeSince(uint64_t mark) { m_memory.freeSince(mark); }
    // What the CPU writes, at `written` until the bake is submitted (null in a dry run).
    uint64_t upload(uint64_t bytes, void** written);
    template <class T>
    uint64_t upload(const std::vector<T>& data) {
        void* to;
        const uint64_t at = upload(std::max<size_t>(1, data.size()) * sizeof(T), &to);
        if (to && !data.empty())
            std::memcpy(to, data.data(), data.size() * sizeof(T));
        return at;
    }

    // An image (or numbers) for the CPU: where the shaders write it, and where it is in the readback memory.
    struct Output {
        uint64_t address = 0;
        Place at;
        uint64_t size = 0;
    };
    Output output(uint64_t bytes);
    // Of what the shaders go on using where it is.
    Output outputCopyOf(uint64_t address, uint64_t bytes);
    const uint8_t* read(const Output& o) const { return m_slot->readback[o.at.block].mapped + o.at.offset; }

    // ---- Commands.
    void begin(uint64_t uploadBytes);
    void end();
    VkCommandBuffer commands() const { return m_slot->commands[m_slot->used - 1]; }
    // Everything recorded so far is done before what comes next.
    void barrier();
    // The stage recorded is over: its time is kept under the name.
    void lap(const std::string& name);
    // What comes next can't be split and its time isn't known: a submission of its own.
    void expectUnknown();

    void dispatch(const Spirv& shader, const Push& push, uint32_t x, uint32_t y = 1);
    // Over `count` items, `local` a group, in dispatches of what the stage's pace allows.
    void dispatchItems(const std::string& stage, const Spirv& shader, Push push, uint64_t count, uint32_t local = 64);
    // Over w x h texels, in rows of 8 x 8 groups, or parts of a row: of the rows of groups, `rows` from `firstRow` on.
    void dispatchTexels(const std::string& stage, const Spirv& shader, Push push, uint32_t w, uint32_t h, Condition when = Always,
                        double firstItems = kFirstDispatchItems, uint32_t firstRow = 0, uint32_t rows = ~0u);
    // Which texels of the atlas a chart may have: the others take next to no time, and are most of some rows.
    void setCharts(const Atlas& atlas);
    // A condition's indirect dispatches, kMostIndirect of them: for condition.comp.
    uint64_t indirectOf(Condition when) const { return m_indirect + when * kMostIndirect * sizeof(VkDispatchIndirectCommand); }
    static constexpr uint32_t kMostIndirect = 1024;   // of each condition

    void clear(uint64_t part, uint64_t address, uint64_t words);
    // An acceleration structure in memory of its own; `reference`: what a shader or an instance knows it by.
    VkAccelerationStructureKHR structure(uint64_t address, uint64_t size, VkAccelerationStructureTypeKHR type, uint64_t* reference);

    // Once it is done: learns the stages' pace, and prints their times if asked to (PATINA_STAGE_TIMES).
    void readTimes(const char* part, bool print);

private:
    // Dispatches of one stage, between a stamp and the next: in so many waves (pace.hpp), the barriers between them.
    struct Stretch {
        std::string stage;
        double items;
        uint32_t waves;
        uint32_t firstStamp;
    };
    struct Lap {
        std::string name;
        uint32_t lastStamp;
    };
    struct Stamps {
        std::vector<uint64_t> ticks;
        float nsPerTick;
        double ns(uint32_t from, uint32_t to) const { return double(ticks[to] - ticks[from]) * nsPerTick; }
        uint32_t count() const { return static_cast<uint32_t>(ticks.size()); }
    };

    // What comes next: how many of the stage it is timed for (0: it isn't), about how long they take, and how long a wave is at most.
    struct Expected {
        double items = 0, ns = 0, startNs = 0, waveNs = 1e30;
        bool timed = true;   // false: only a guess
    };

    Place reserveReadback(uint64_t bytes);
    // It gets a submission of its own if this one would get longer than the pace allows.
    void expect(const std::string& stage, const Expected& what);
    void openCommands();
    void closeCommands();
    void copy(VkBuffer from, uint64_t fromAt, VkBuffer to, uint64_t toAt, uint64_t bytes);
    // The buffer a piece of the device's memory is in.
    const Buffer& holds(uint64_t address) const;
    void bind(const Spirv& shader, const Push& push);
    void dispatchIf(Condition when, const Spirv& shader, const Push& push, uint32_t x, uint32_t y, const Expected& what);
    void stamp();
    void learnPace(const Stamps& stamps) const;
    void printTimes(const char* part, const Stamps& stamps) const;

    Device& m_device;
    Slot* m_slot;
    bool m_fullSpeed;
    double m_mostSubmissionNs;
    Blocks m_memory, m_readback;
    uint64_t m_uploadCopy = 0;
    std::vector<Output> m_copies;   // from the device's memory, at the end

    double m_submissionNs = 0;      // what the open submission takes so far, in so many waves
    uint32_t m_submissionWaves = 0;
    VkPipeline m_bound = VK_NULL_HANDLE;
    std::map<const uint32_t*, VkPipeline> m_pipelines;
    std::vector<VkAccelerationStructureKHR> m_structures;

    uint64_t m_indirect = 0;
    VkDispatchIndirectCommand* m_indirectWritten = nullptr;
    uint32_t m_indirectCount[kConditions] = {};

    uint32_t m_width = 0, m_height = 0, m_groupsAcross = 0, m_groupsDown = 0;   // the atlas
    std::vector<uint32_t> m_coveredBefore;   // the texels a chart may have before each group of its row, and in all of it

    uint32_t m_stampCount = 0;
    std::vector<Lap> m_laps;
    std::map<size_t, uint32_t> m_lapDispatches;
    std::vector<Stretch> m_stretches;
    std::string m_stage;            // the open stretch's
    double m_stretchNs = 0, m_stretchItems = 0;   // (m_stretchNs: without the waves' starts)
    uint32_t m_stretchWaves = 0;
    bool m_newWave = true, m_closeStretch = false;   // (what comes next starts a wave; and a stretch)
};

} // namespace patina::gpu
