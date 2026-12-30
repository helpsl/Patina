#include "gpu.hpp"

#include "../bake_inputs.hpp"
#include "../plan.hpp"
#include "../detail.hpp"
#include "../flow.hpp"
#include "../generators.hpp"
#include "device.hpp"
#include "shaders.hpp"
#include "spirv_graph.hpp"

#include <atomic>
#include <bit>
#include <condition_variable>
#include <cstring>
#include <format>
#include <functional>
#include <mutex>
#include <set>

namespace patina::gpu {

using namespace detail;

namespace {

using uint = uint32_t;
using vec3 = Vec3;
#include "shaders/part.h"

constexpr double kSeconds = 20;          // a bake that takes longer is given up (one is some hundredths)
constexpr double kDispatch = 1.5e6;      // ns a dispatch should take at most, so a frame beside it never waits for long
constexpr double kFirst = 131072;        // items in a dispatch of a stage not yet timed
constexpr double kCopied = 0.2;          // ns a byte copied between two memories may take
constexpr double kEmpty = 0.15;          // ns a texel no chart has takes
constexpr uint32_t kIndirect = 1024;     // dispatches that hang on each condition, at most
constexpr uint32_t kSlices = 64;         // dispatches of one conditional pass, at most
enum Condition { Always = -1, Reached, Differs, Placed, kConditions };   // condition.comp's

// What a dispatch is told: a shader's own parameters (part.h) between the part and its first group.
struct Push {
    uint64_t part = 0;
    char by[84] = {};
    uint32_t firstGroup = 0;
};
static_assert(sizeof(Push) == 96);
template <class T>
Push With(uint64_t part, const T& parameters) {
    static_assert(sizeof(T) <= sizeof(Push::by) && std::is_trivially_copyable_v<T>);
    Push out;
    out.part = part;
    std::memcpy(out.by, &parameters, sizeof(T));
    return out;
}
static_assert(sizeof(shared::BranchKind) == 14 * 4 && sizeof(shared::FleckKind) == 7 * 4 && sizeof(shared::FlowKind) == 8 * 4 && sizeof(TexelPoint) == 16);

// How long each stage takes on this device, from the bakes before: what a dispatch of it may cover.
class Pace {
public:
    // What an item takes, in ns; `first`: how many a dispatch of a stage not yet timed may have.
    double each(const std::string& stage, double first) {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto at = m_ns.find(stage);
        return at == m_ns.end() ? kDispatch / first : at->second;
    }
    void took(const std::string& stage, double each) {
        std::lock_guard<std::mutex> lock(m_mutex);
        const double now = std::max(0.02, 1.25 * each);   // (a little in hand)
        const auto [at, added] = m_ns.try_emplace(stage, now);
        if (!added)
            at->second = std::min(now, 2 * at->second);   // (a time may hold a wait for a frame: longer, never shorter)
    }
    // The groups (or rows of them) of a dispatch.
    uint32_t groups(double most, double least) const { return fixed ? fixed.load() : static_cast<uint32_t>(std::clamp(most, least, 65535.0)); }
    std::atomic<uint32_t> fixed = 0;   // (the tests': whatever the pace)
    std::atomic<double> submission = 0;   // ns (SetPace; 0: a bake is one)

private:
    std::mutex m_mutex;
    std::map<std::string, double> m_ns;
};
Pace s_pace;

// The bake written into command buffers, one for each submission of the host's pace (all in one without); or (no slot) only
// how much memory it takes: the same code runs twice.
class Recording {
public:
    Recording(Device& device, Slot* slot)
      : g(device), m_slot(slot), m_submission(s_pace.submission), m_dispatch(m_submission > 0 ? std::min(m_submission, kDispatch) : kDispatch) { }
    ~Recording() {
        for (VkAccelerationStructureKHR s : m_structures)
            g.vk.DestroyAccelerationStructureKHR(g.handle, s, nullptr);
    }
    Recording(const Recording&) = delete;

    bool dry() const { return !m_slot; }
    uint64_t deviceSize = 0, uploadSize = 0, readbackSize = 0;

    uint64_t memory(uint64_t bytes, uint64_t align = 16) {
        m_top = (m_top + align - 1) / align * align;
        const uint64_t at = m_top;
        m_top += bytes;
        deviceSize = std::max(deviceSize, m_top);
        return (dry() ? kNowhere : m_slot->device.address) + at;
    }
    // Memory taken after a mark is free again (for what is recorded later) once it is back at it.
    uint64_t mark() const { return m_top; }
    void back(uint64_t mark) { m_top = mark; }

    // What the CPU writes; its place is `written` until the bake is submitted.
    uint64_t upload(uint64_t bytes, void** written) {
        uploadSize = (uploadSize + 15) / 16 * 16;
        const uint64_t at = uploadSize;
        uploadSize += bytes;
        *written = dry() ? nullptr : m_slot->upload.mapped + at;
        return (dry() ? kNowhere : g.uploadIsLocal ? m_slot->upload.address : m_uploadCopy) + at;
    }
    template <class T>
    uint64_t upload(const std::vector<T>& data) {
        void* to;
        const uint64_t at = upload(std::max<size_t>(1, data.size()) * sizeof(T), &to);
        if (to && !data.empty())
            std::memcpy(to, data.data(), data.size() * sizeof(T));
        return at;
    }
    // An image (or numbers) for the CPU: where the shaders write it, and where it will be in the readback memory.
    struct Out {
        uint64_t address = 0, offset = 0, size = 0;
    };
    Out readback(uint64_t bytes) {
        readbackSize = (readbackSize + 63) / 64 * 64;
        Out out{0, readbackSize, bytes};
        readbackSize += bytes;
        out.address = g.readbackIsLocal ? (dry() ? kNowhere : m_slot->readback.address) + out.offset : memory(bytes);
        if (!g.readbackIsLocal)
            m_copies.push_back(out);
        return out;
    }
    // Numbers that stay where they are, copied for the CPU at the end.
    Out copied(uint64_t address, uint64_t bytes) {
        readbackSize = (readbackSize + 63) / 64 * 64;
        const Out out{address, readbackSize, bytes};
        readbackSize += bytes;
        m_copies.push_back(out);
        return out;
    }

    void begin(uint64_t uploadBytes) {
        if (!g.uploadIsLocal)
            m_uploadCopy = memory(uploadBytes, 256);
        void* table;
        m_indirect = upload(sizeof(VkDispatchIndirectCommand) * kIndirect * kConditions, &table);
        m_indirectAt = static_cast<VkDispatchIndirectCommand*>(table);
        if (dry())
            return;
        std::memset(table, 0, sizeof(VkDispatchIndirectCommand) * kIndirect * kConditions);
        g.check(g.vk.ResetCommandPool(g.handle, m_slot->pool, 0), "vkResetCommandPool");
        m_slot->used = 0;
        open();
        g.vk.CmdResetQueryPool(commands(), m_slot->queries, 0, kQueries);
        stamp();
        if (!g.uploadIsLocal)
            copy(m_slot->upload.buffer, 0, m_slot->device.buffer, m_uploadCopy - m_slot->device.address, uploadBytes);
        barrier();
        lap("upload");
    }
    void end() {
        if (dry())
            return;
        for (const Out& o : m_copies)
            copy(m_slot->device.buffer, o.address - m_slot->device.address, m_slot->readback.buffer, o.offset, o.size);
        VkMemoryBarrier seen{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        g.vk.CmdPipelineBarrier(commands(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &seen, 0, nullptr, 0, nullptr);
        g.check(g.vk.EndCommandBuffer(commands()), "vkEndCommandBuffer");
    }

    // What comes next takes about so long: into a submission of its own if this one would get longer than the pace allows.
    // (What is recorded is done in the same order either way: a barrier holds for every submission before it.)
    // Each stretch of one stage is timed by itself; `items`: of what it is told of next time (0: not told).
    void about(const std::string& stage, double items, double ns) {
        if (dry())
            return;
        if (m_submission <= 0 || m_filled <= 0 || m_filled + ns <= m_submission) {
            if (m_stretch > 0 && (stage != m_stage || m_stretch + ns > m_dispatch))
                stamp();
        } else {
            stamp();
            g.check(g.vk.EndCommandBuffer(commands()), "vkEndCommandBuffer");
            open();
            if (m_stamps < kQueries)
                m_opens.push_back(m_stamps);
            stamp();
        }
        m_filled += ns, m_stretch += ns, m_items += items;
        m_stage = stage;
    }
    // A step that can't be split and whose time isn't known: a submission of its own.
    void whole() { about("", 0, std::max(m_submission, kDispatch)); }

    // Everything recorded so far is done before what comes next.
    void barrier() {
        if (dry())
            return;
        VkMemoryBarrier all{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
        g.vk.CmdPipelineBarrier(commands(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &all, 0, nullptr, 0, nullptr);
    }
    // The stage recorded is over: its time is kept under the name.
    void lap(const std::string& name) {
        if (dry())
            return;
        if (m_stamps < kQueries)
            m_laps.push_back({name, m_stamps});
        stamp();
    }

    // One dispatch over groups.
    void run(const Spirv& shader, const Push& push, uint32_t x, uint32_t y = 1) {
        if (dry())
            return;
        bind(shader, push);
        g.vk.CmdDispatch(commands(), x, y, 1);
    }
    // Over `count` items, 64 (or `local`) a group, in dispatches of what the stage's pace allows.
    void items(const std::string& stage, const Spirv& shader, Push push, uint64_t count, uint32_t local = 64) {
        if (dry() || !count)
            return;
        const double each = s_pace.each(stage, kFirst);
        const uint32_t groups = static_cast<uint32_t>((count + local - 1) / local);
        const uint32_t atOnce = s_pace.groups(m_dispatch / each / local, 16);
        for (uint32_t from = 0; from < groups; from += atOnce) {
            push.firstGroup = from;
            const uint32_t x = std::min(atOnce, groups - from);
            about(stage, double(local) * x, each * local * x);
            run(shader, push, x);
        }
        m_dispatches[m_laps.size()] += (groups + atOnce - 1) / atOnce;
    }
    // Which texels of the atlas a chart may have: the others take next to no time, and are most of some rows.
    void covers(const Atlas& atlas) {
        m_across = (atlas.width + 7) / 8, m_down = (atlas.height + 7) / 8, m_width = atlas.width, m_height = atlas.height;
        m_covered.assign(size_t(m_across + 1) * m_down, 0);   // (before each group of its row)
        for (const Atlas::Chart& c : atlas.charts)
            for (int y = c.y0 / 8; y < std::min<int>((c.y1 + 7) / 8, m_down); ++y)
                for (int x = c.x0 / 8; x < std::min<int>((c.x1 + 7) / 8, m_across); ++x)
                    m_covered[size_t(y) * (m_across + 1) + x + 1] = 64;
        for (uint32_t y = 0; y < m_down; ++y)
            for (uint32_t x = 0; x < m_across; ++x)
                m_covered[size_t(y) * (m_across + 1) + x + 1] += m_covered[size_t(y) * (m_across + 1) + x];
    }
    // Over w x h texels, in rows of 8 x 8 groups, or parts of a row.
    void texels(const std::string& stage, const Spirv& shader, Push push, uint32_t w, uint32_t h, Condition when = Always, double first = kFirst) {
        if (dry() || !w || !h)
            return;
        const uint32_t across = (w + 7) / 8, rows = (h + 7) / 8;
        const double each = s_pace.each(stage, first);
        const bool whole = w == m_width && h == m_height;
        const auto covered = [&](uint32_t y, uint32_t x0, uint32_t x1) {
            return whole ? double(m_covered[size_t(y) * (m_across + 1) + x1] - m_covered[size_t(y) * (m_across + 1) + x0]) : 64.0 * (x1 - x0);
        };
        const auto time = [&](double items, double groups) { return items * each + groups * 64 * kEmpty; };
        const uint32_t least = when == Always ? 1 : (rows + kSlices - 1) / kSlices;
        for (uint32_t from = 0; from < rows;) {
            uint32_t y = 0, x = across;
            double items = 0;
            while (from + y < rows) {
                const double row = covered(from + y, 0, across);
                if (s_pace.fixed ? y == s_pace.fixed : y >= least && time(items + row, double(across) * (y + 1)) > m_dispatch)
                    break;
                items += row, ++y;
            }
            if (when != Always) {
                if (m_counts[when] == kIndirect)
                    throw GpuError("too many dispatches");
                push.firstGroup = from;
                about("", 0, time(items, double(across) * y));
                const uint32_t at = when * kIndirect + m_counts[when]++;
                m_indirectAt[at] = {across, y, 1};
                bind(shader, push);
                const uint64_t buffer = g.uploadIsLocal ? m_slot->upload.address : m_slot->device.address;
                g.vk.CmdDispatchIndirect(commands(), g.uploadIsLocal ? m_slot->upload.buffer : m_slot->device.buffer,
                                         m_indirect - buffer + at * sizeof(VkDispatchIndirectCommand));
                ++m_dispatches[m_laps.size()];
            } else
                for (uint32_t at = 0; at < across; at += x) {
                    x = across - at;
                    if (y == 1 && !s_pace.fixed && time(items, across) > m_dispatch) {   // (a row that is too much by itself)
                        x = 1;
                        while (at + x < across && time(covered(from, at, at + x + 1), x + 1) <= m_dispatch)
                            ++x;
                    }
                    const double part = x == across ? items : covered(from, at, at + x);
                    push.firstGroup = at << 16 | from;
                    about(stage, part, time(part, double(x) * y));
                    run(shader, push, x, y);
                    ++m_dispatches[m_laps.size()];
                }
            from += y;
        }
    }
    uint64_t indirect(Condition when) const { return m_indirect + when * kIndirect * sizeof(VkDispatchIndirectCommand); }

    void clear(const Spirv& shader, uint64_t part, uint64_t address, uint64_t words, uint32_t value = 0) {
        items("clear", shader, With(part, ClearParameters{address, static_cast<uint32_t>(words), value}), words);
    }

    // An acceleration structure's memory, and itself.
    VkAccelerationStructureKHR structure(uint64_t address, uint64_t size, VkAccelerationStructureTypeKHR type, uint64_t* reference) {
        VkAccelerationStructureCreateInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        info.buffer = m_slot->device.buffer;
        info.offset = address - m_slot->device.address;
        info.size = size;
        info.type = type;
        VkAccelerationStructureKHR out = VK_NULL_HANDLE;
        g.check(g.vk.CreateAccelerationStructureKHR(g.handle, &info, nullptr, &out), "vkCreateAccelerationStructureKHR");
        m_structures.push_back(out);
        VkAccelerationStructureDeviceAddressInfoKHR where{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        where.accelerationStructure = out;
        *reference = g.vk.GetAccelerationStructureDeviceAddressKHR(g.handle, &where);
        return out;
    }
    VkCommandBuffer commands() const { return m_slot->commands[m_slot->used - 1]; }
    const uint8_t* read(const Out& o) const { return m_slot->readback.mapped + o.offset; }

    // Once it is done: how long each stage took, for the next bake's dispatches and PATINA_STAGE_TIMES.
    void times(const char* part, bool print) {
        const uint32_t count = std::min(m_stamps, kQueries);
        std::vector<uint64_t> at(count);
        if (count < 2 || g.vk.GetQueryPoolResults(g.handle, m_slot->queries, 0, count, count * 8, at.data(), 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
            return;
        const auto ns = [&](uint32_t from, uint32_t to) { return double(at[to] - at[from]) * g.nsPerTick; };
        // A stage's items each took what they did in the middle one of its stretches: another program's turn on the card,
        // which a stretch's time holds too, is only in some of them.
        std::map<std::string, std::vector<std::pair<double, double>>> stretches;
        for (const Stretch& s : m_stretches)
            if (s.from + 1 < count)
                stretches[s.stage].push_back({ns(s.from, s.from + 1) / s.items, s.items});
        for (auto& [stage, each] : stretches) {
            double all = 0, before = 0;
            for (const auto& [time, items] : each)
                all += items;
            if (all <= 20000)
                continue;
            std::sort(each.begin(), each.end());
            for (const auto& [time, items] : each)
                if ((before += items) >= all / 2) {
                    s_pace.took(stage, time);
                    break;
                }
        }
        if (print) {
            const std::set<uint32_t> opens(m_opens.begin(), m_opens.end());   // (between two submissions the card was somebody else's)
            std::vector<double> took;
            double all = 0;
            uint32_t from = 0;
            for (uint32_t k = 1; k <= count; ++k)
                if (k == count || opens.contains(k)) {
                    took.push_back(ns(from, k - 1) * 1e-6), all += took.back(), from = k;
                }
            std::sort(took.begin(), took.end());
            std::fprintf(stderr, "patina submissions %s %u: %.2f, half to %.2f, 9 of 10 to %.2f, longest %.2f\n", part, m_slot->used, all,
                         took[took.size() / 2], took[took.size() * 9 / 10], took.back());
            for (uint32_t k = 1, lap = 0; lap < m_laps.size(); ++lap) {
                double took = 0;
                for (; k <= m_laps[lap].second && k < count; ++k)
                    took += opens.contains(k) ? 0 : ns(k - 1, k);
                std::fprintf(stderr, "patina stage %s gpu.%s (%u dispatches) %.2f\n", part, m_laps[lap].first.c_str(), m_dispatches[lap], took * 1e-6);
            }
        }
    }

private:
    static constexpr uint64_t kNowhere = 1ull << 20;   // (an address for the dry run: not 0)
    // Dispatches of one stage, from one stamp to the next.
    struct Stretch {
        std::string stage;
        double items;
        uint32_t from;
    };
    // The next command buffer: nothing is bound in it yet.
    void open() {
        if (m_slot->used == m_slot->commands.size()) {
            VkCommandBufferAllocateInfo more{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            more.commandPool = m_slot->pool;
            more.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            more.commandBufferCount = 1;
            VkCommandBuffer made = VK_NULL_HANDLE;
            g.check(g.vk.AllocateCommandBuffers(g.handle, &more, &made), "vkAllocateCommandBuffers");
            m_slot->commands.push_back(made);
        }
        ++m_slot->used;
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        g.check(g.vk.BeginCommandBuffer(commands(), &info), "vkBeginCommandBuffer");
        m_bound = VK_NULL_HANDLE;
        m_filled = 0;
    }
    void copy(VkBuffer from, uint64_t fromAt, VkBuffer to, uint64_t toAt, uint64_t bytes) {
        const uint64_t atOnce = m_submission > 0 ? std::max<uint64_t>(1 << 16, static_cast<uint64_t>(m_submission / kCopied) / 16 * 16) : bytes;
        for (uint64_t at = 0; at < bytes; at += atOnce) {
            const VkBufferCopy piece{fromAt + at, toAt + at, std::min(atOnce, bytes - at)};
            about("", 0, double(piece.size) * kCopied);
            g.vk.CmdCopyBuffer(commands(), from, to, 1, &piece);
        }
    }
    void bind(const Spirv& shader, const Push& push) {
        VkPipeline& pipeline = m_pipelines[shader.code];
        if (!pipeline)
            pipeline = g.pipeline(shader.code, shader.words);
        if (pipeline != m_bound)
            g.vk.CmdBindPipeline(commands(), VK_PIPELINE_BIND_POINT_COMPUTE, pipeline), m_bound = pipeline;
        g.vk.CmdPushConstants(commands(), g.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
    }
    void stamp() {
        barrier();   // (without it a card may write the time before what comes ahead of it is done)
        if (!dry() && m_stamps < kQueries)
            g.vk.CmdWriteTimestamp(commands(), VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_slot->queries, m_stamps);
        if (m_items > 0)
            m_stretches.push_back({m_stage, m_items, m_stamps - 1});
        m_stretch = m_items = 0;
        ++m_stamps;
    }

    Device& g;
    Slot* m_slot;
    double m_submission, m_dispatch, m_filled = 0;   // ns: a submission's and a dispatch's most, and what the open one has
    uint64_t m_top = 0, m_uploadCopy = 0, m_indirect = 0;
    VkDispatchIndirectCommand* m_indirectAt = nullptr;
    uint32_t m_counts[kConditions] = {}, m_stamps = 0;
    VkPipeline m_bound = VK_NULL_HANDLE;
    std::map<const uint32_t*, VkPipeline> m_pipelines;
    std::vector<Out> m_copies;
    std::vector<std::pair<std::string, uint32_t>> m_laps;   // each with the stamp at its end
    uint32_t m_across = 0, m_down = 0, m_width = 0, m_height = 0;   // the atlas, in groups and in texels
    std::vector<uint32_t> m_covered;
    std::vector<uint32_t> m_opens;   // the stamps that begin a submission
    std::map<size_t, uint32_t> m_dispatches;   // of each lap
    std::vector<Stretch> m_stretches;
    std::string m_stage;   // the open stretch's, with its time and items so far
    double m_stretch = 0, m_items = 0;
    std::vector<VkAccelerationStructureKHR> m_structures;
};

// What the CPU works out of the part before its upload: the same for the dry run and the real one.
struct Prepared {
    const Material::Impl& m;
    std::vector<Val> params;
    std::vector<uint32_t> triChart;
    std::vector<float> chartScale, chartTexel;
    std::vector<float> chartAngle, contacts;
    std::vector<float> area;            // the triangles', square metres (0: not in the box)
    uint64_t binned = 0;                 // (tile, triangle) pairs
    std::vector<Occluders::Node> nodes;  // for a device with no rays
    std::vector<Occluders::Tri> tris;
    bool split = false, masked = false, hasHeight = false, extra = false;
    GraphOptions graph;
    Shader material;
    struct Generator {
        Shader shader;                   // its expression's
        Shader stops, drawn;             // branches: the operations after the first (branch_tree.glsl)
        Shader flaws, speeds;            // and what the surface is like, if it says (source.comp)
        bool placed = false, tainted = false;
        BranchOptions branches;
        float amount = 0;
        int map = 0;
    };
    std::vector<Generator> generators;
    int maps = 5;
    uint32_t placedMaps = 0;
};

Prepared Prepare(const Device& g, const PartInput& in) {
    const Material* material = in.look.material ? in.look.material : Material::Builtin("worn_paint");
    Prepared out{.m = material->impl()};
    const Material::Impl& m = out.m;
    out.params = ParamsOf(m, in.look);
    const Mesh& mesh = in.mesh;
    const size_t triangles = mesh.indices.size() / 3;
    out.triChart.assign(triangles, 0xffffffffu);
    const float texel = 1 / in.atlas.texelsPerUnit * in.pose.scale;
    for (uint32_t c = 0; c < in.atlas.charts.size(); ++c) {
        const Atlas::Chart& chart = in.atlas.charts[c];
        out.chartScale.push_back(chart.scale);
        out.chartTexel.push_back(texel / chart.scale);
        out.chartAngle.push_back(chart.angle);
        for (uint32_t i : chart.triangles) {
            out.triChart[i / 3] = c;
            // (tris.comp's and bin.comp's sums)
            float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
            for (int k = 0; k < 3; ++k) {
                const Vertex& v = mesh.vertices[mesh.indices[i + k]];
                const float at[2] = {v.uv[0] * in.atlas.width, v.uv[1] * in.atlas.height};
                for (int a = 0; a < 2; ++a)
                    lo[a] = std::min(lo[a], at[a]), hi[a] = std::max(hi[a], at[a]);
            }
            const int x0 = std::max(0, int(std::floor(lo[0])) - kGutter), x1 = std::min(int(in.atlas.width) - 1, int(std::ceil(hi[0])) + kGutter);
            const int y0 = std::max(0, int(std::floor(lo[1])) - kGutter), y1 = std::min(int(in.atlas.height) - 1, int(std::ceil(hi[1])) + kGutter);
            if (x0 <= x1 && y0 <= y1)
                out.binned += uint64_t(x1 / 16 - x0 / 16 + 1) * uint64_t(y1 / 16 - y0 / 16 + 1);
        }
    }
    std::vector<Vec3> posed(mesh.vertices.size());
    for (size_t i = 0; i < posed.size(); ++i)
        posed[i] = in.pose.point(mesh.vertices[i].position);
    out.area.resize(triangles);
    for (size_t i = 0; i < triangles; ++i) {
        const Vec3 &a = posed[mesh.indices[3 * i]], &b = posed[mesh.indices[3 * i + 1]], &c = posed[mesh.indices[3 * i + 2]];
        out.area[i] = shared::AreaOf(a, b, c);
    }
    for (const Contact& c : in.contacts)
        out.contacts.insert(out.contacts.end(), {c.centre.x, c.centre.y, c.centre.z, c.radius, c.strength});

    const BakeOptions& options = in.options;
    out.split = options.split;
    const bool fine = in.look.detail && m.fine.on;
    out.masked = (options.split || options.neutral) && m.mask.on;
    out.extra = m.extra.what != Material::Impl::SecondLook::None;
    // (bake.cpp keeps heights it isn't asked for as well: only time is lost there)
    out.hasHeight = m.hasHeight && (in.normals || options.height) && !(fine && !m.fine.normals);
    out.graph = {.detailed = in.look.detail && !m.detailLayers.empty(), .fine = fine, .masked = out.masked, .height = out.hasHeight};
    const auto written = [](auto&& write) {
        try {
            return write();
        } catch (const std::runtime_error& e) {
            throw GpuError(e.what());
        }
    };
    out.material = written([&] {
        const Spirv& shader = in.options.tile.pixels ? kMaterial_REPEAT : kMaterial;
        return WriteMaterial(shader.code, shader.words, m, out.graph, out.params);
    });

    // The generators, and which maps read the placement.
    const BakePlan plan = PlanOf(m, options, !in.contacts.empty());
    out.maps = static_cast<int>(plan.maps.size());
    if (out.maps > 32)
        throw GpuError("a material of too many maps");
    for (int i = 0; i < out.maps; ++i)
        out.placedMaps |= uint32_t(plan.neutral[i] != PlannedStage::Same) << i;
    ExprContext once;
    once.params = out.params.data();
    bool rays = false;
    for (const PlannedStage& stage : plan.stages) {
        if (stage.kind != PlannedStage::Drawn)
            continue;
        const Material::Impl::Generator& gen = *stage.generator;
        Prepared::Generator p;
        p.map = stage.map;
        p.placed = stage.placed;
        p.tainted = stage.neutral != PlannedStage::Same;
        const bool flow = gen.type == "flow";
        if (gen.type == "branches")
            p.branches = BranchesOf(gen, in.options, once);
        if (gen.type == "scratches" || gen.type == "flecks")
            p.amount = gen.amount.eval(once).v[0];
        if (gen.type == "scratches" || gen.type == "flecks" || gen.type == "blur" || gen.type == "branches" || flow) {
            const bool tile = in.options.tile.pixels;
            const Spirv& shader = gen.type == "scratches" ? (tile ? kScratches_REPEAT : kScratches) : gen.type == "flecks" ? (tile ? kFlecks_REPEAT : kFlecks) : gen.type == "blur" ? (tile ? kSource_REPEAT : kSource) : gen.type == "branches" ? kBranch_lines
                                  : g.rays ? kFlow_RAYS : kFlow;
            const auto over = [&](const Spirv& s) { return written([&] { return WriteExpression(s.code, s.words, gen.density, out.params); }); };
            p.shader = over(shader);
            if (gen.type == "branches")
            {
                p.stops = over(kBranch_stops), p.drawn = over(kBranch_draw);
                for (const auto& [from, to] : {std::pair{&gen.imperfections, &p.flaws}, {&gen.growth, &p.speeds}})
                    if (*from)
                        *to = written([&] { return WriteExpression(kSource.code, kSource.words, **from, out.params); });
            }
        }
        if (flow && !g.atomics64)
            throw GpuError("no 64-bit atomics for the flow");
        rays = rays || flow || gen.type == "exposure";
        out.generators.push_back(std::move(p));
    }
    if (rays && in.reach > 0 && !g.rays) {
        Occluders occluders;
        occluders.add(mesh, in.pose);
        occluders.build();
        out.nodes = occluders.nodes();
        out.tris = occluders.triangles();
    }
    return out;
}

struct Outputs {
    Recording::Out albedo, rough, mask, normal, vAlbedo, vRough, vNormal, placement, flags, extra, vExtra, height, vHeight;
    uint32_t halfWidth = 0, halfHeight = 0;
};

class Recorder {
public:
    Recorder(Recording& r, Device& g, const PartInput& in, const Prepared& pre)
      : r(r), g(g), in(in), pre(pre) { }

    Outputs record(uint64_t uploadBytes) {
        const uint32_t W = in.atlas.width, H = in.atlas.height;
        const uint64_t N = uint64_t(W) * H;
        const uint64_t triangles = in.mesh.indices.size() / 3;
        const Material::Impl& m = pre.m;
        r.begin(uploadBytes);

        // The part, and where everything of it is.
        PartData& p = data;
        p.vertices = r.upload(in.mesh.vertices);
        static_assert(sizeof(Vertex) == 32);
        p.faceUV = r.upload(in.atlas.faceUV);
        p.indices = r.upload(in.mesh.indices);
        p.triChart = r.upload(pre.triChart);
        p.chartScale = r.upload(pre.chartScale);
        p.chartTexel = r.upload(pre.chartTexel);
        p.chartAngle = r.upload(pre.chartAngle);
        p.contacts = r.upload(pre.contacts);
        p.contactCount = static_cast<uint32_t>(in.contacts.size());
        p.tris = r.memory(triangles * sizeof(TriData));
        p.position = r.memory(N * 12);
        p.normal = r.memory(N * 12);
        p.uv = r.memory(N * 8);
        p.dist = r.memory(N * 4);
        p.chart = r.memory(N * 4);
        for (int i = 0; i < pre.maps; ++i)
            p.maps[i] = p.neutral[i] = r.memory(N * 4);
        for (int i = 0; i < pre.maps; ++i)
            if (pre.placedMaps >> i & 1)
                p.neutral[i] = 0;
        for (size_t i = 0; i < pre.generators.size(); ++i) {
            // (a generator drawn again from neutral maps; a placed one is 0 without the placement, but flecks keep their pattern)
            const std::string& type = m.generators[i].type;
            const Prepared::Generator& gen = pre.generators[i];
            const bool again = gen.tainted && (type == "scratches" || type == "flecks" || type == "blur" || ((type == "flow" || type == "branches") && !gen.placed));
            for (int k = 0; again && k < (SecondMap(type) ? 2 : 1); ++k)
                p.neutral[gen.map + k] = r.memory(N * 4);
        }
        Outputs out;
        out.flags = r.readback(sizeof(FlagData));
        out.albedo = r.readback(N * 4), out.rough = r.readback(N * 4), out.mask = r.readback(N * 4);
        p.flags = out.flags.address, p.outAlbedo = out.albedo.address, p.outRough = out.rough.address, p.outMask = out.mask.address;
        if (pre.hasHeight)
            out.normal = r.readback(N * 4), p.outNormal = out.normal.address;
        if (pre.extra)
            out.extra = r.readback(N * 4), p.outExtra = out.extra.address;
        if (pre.split) {
            out.vAlbedo = r.readback(N * 4), out.vRough = r.readback(N * 4);
            p.outVAlbedo = out.vAlbedo.address, p.outVRough = out.vRough.address;
            if (pre.hasHeight)
                out.vNormal = r.readback(N * 4), p.outVNormal = out.vNormal.address;
            if (pre.extra)
                out.vExtra = r.readback(N * 4), p.outVExtra = out.vExtra.address;
            if (m.mask.on) {
                out.halfWidth = std::max(1u, W / 2), out.halfHeight = std::max(1u, H / 2);
                out.placement = r.readback(uint64_t(out.halfWidth) * out.halfHeight * 4);
                p.outPlacement = out.placement.address;
            }
        }
        p.seed = Mix64(in.look.seed);
        std::memcpy(p.poseR, in.pose.r, sizeof p.poseR);
        p.poseT[0] = in.pose.t.x, p.poseT[1] = in.pose.t.y, p.poseT[2] = in.pose.t.z;
        p.poseScale = in.pose.scale;
        if (m.stock >= 0) {
            const StockFrame s = StockOf(m, pre.params, in.pose);
            std::copy(s.turn, s.turn + 9, p.stockTurn);
            p.stockFrom[0] = s.from.x, p.stockFrom[1] = s.from.y, p.stockFrom[2] = s.from.z;
            p.stockAt[0] = s.at.x, p.stockAt[1] = s.at.y, p.stockAt[2] = s.at.z;
            p.stockScale = s.scale;
        }
        p.texel = texel = 1 / in.atlas.texelsPerUnit * in.pose.scale;
        p.wide[0] = EdgeReach(texel).share, p.wide[1] = BroadReach(texel).share, p.wide[2] = EnclosureReach(texel).share;
        const BakeOptions::Tile& tile = in.options.tile;
        p.tile = tile.metres, p.tilePixels = tile.pixels, p.tileMargin = tile.margin, p.tileImages = tile.images;
        p.width = W, p.height2 = H, p.triCount = static_cast<uint32_t>(triangles), p.mapCount = static_cast<uint32_t>(pre.maps);
        p.split = pre.split, p.samples = static_cast<uint32_t>(m.samples), p.hasHeight = pre.hasHeight;
        p.maskOn = pre.split && m.mask.on, p.placedMaps = pre.placedMaps;
        part = partFor({});

        const uint64_t working = r.mark();
        r.clear(kClear, part, p.flags, sizeof(FlagData) / 4);
        measure();
        r.back(working);
        generate();
        r.back(working);
        shade(out);
        for (const Own& o : m_parts)
            if (o.to) {
                PartData own = data;
                own.uniforms = o.uniforms, own.noises = o.noises, own.noiseCount = o.noiseCount;
                std::memcpy(o.to, &own, sizeof own);
            }
        r.end();
        return out;
    }

private:
    Recording& r;
    Device& g;
    const PartInput& in;
    const Prepared& pre;
    PartData data{};
    uint64_t part = 0;       // where the shaders find it
    float texel = 0;
    uint64_t rayScene = 0, rayTris = 0;
    struct Own {
        void* to;
        uint64_t uniforms, noises;
        uint32_t noiseCount;
    };
    std::vector<Own> m_parts;

    // The part's data with what a shader's own expressions read: written once everything's place is known.
    uint64_t partFor(const Shader& s) {
        static_assert(sizeof(Noise) == sizeof(NoiseCall));
        Own own{nullptr, r.upload(s.uniforms), r.upload(s.noises),
                static_cast<uint32_t>(s.noises.size())};
        const uint64_t at = r.upload(sizeof(PartData), &own.to);
        m_parts.push_back(own);
        return at;
    }
    template <class T>
    Push with(const T& parameters) const { return With(part, parameters); }
    uint32_t W() const { return in.atlas.width; }
    uint32_t H() const { return in.atlas.height; }
    uint64_t N() const { return uint64_t(W()) * H(); }

    // `count` numbers become the running sum before each.
    void scan(const std::string& stage, uint64_t address, uint32_t count) {
        const uint64_t mark = r.mark();
        std::vector<std::pair<uint64_t, uint32_t>> levels = {{address, count}};
        while (levels.back().second > 512) {
            const uint32_t blocks = (levels.back().second + 511) / 512;
            const uint64_t sums = r.memory(uint64_t(blocks) * 4);
            r.items(stage + " sum", kScan_SUM, with(ScanParameters{levels.back().first, sums, levels.back().second}), blocks, 32);
            r.barrier();
            levels.push_back({sums, blocks});
        }
        for (size_t k = levels.size(); k-- > 0;) {
            const uint32_t blocks = (levels[k].second + 511) / 512;
            r.items(stage + " sum", kScan, with(ScanParameters{levels[k].first, k + 1 < levels.size() ? levels[k + 1].first : 0, levels[k].second}), blocks, 32);
            r.barrier();
        }
        r.back(mark);
    }

    struct Cloud {
        uint64_t ends = 0, points = 0, normals = 0;
        uint32_t mask = 0;
        float perCell = 0;
    };
    // Points over the part, `spacing` apart, in buckets a cell of `radius` across (PointCloud::add and build).
    Cloud cloud(const std::string& stage, float spacing, float radius, uint64_t seed, const PointCloud::Box& box) {
        const float perArea = 1 / (spacing * spacing);
        uint64_t most = 16;
        for (const float a : pre.area)
            most += static_cast<uint64_t>(a * perArea) + 1;
        if (most > 1u << 30)
            throw GpuError("too many points");
        const uint32_t bound = static_cast<uint32_t>(most), buckets = std::bit_ceil(std::max(16u, bound / 4));
        Cloud out;
        out.mask = buckets - 1;
        out.perCell = shared::PerCell(radius);
        out.ends = r.memory(uint64_t(buckets) * 4);
        out.points = r.memory(uint64_t(bound) * 12);
        out.normals = r.memory(uint64_t(bound) * 12);
        const uint64_t mark = r.mark();
        const uint32_t triangles = data.triCount;
        const uint64_t first = r.memory(uint64_t(triangles + 1) * 4), points = r.memory(uint64_t(bound) * 12), normals = r.memory(uint64_t(bound) * 12);
        const uint64_t bounds = r.upload(std::vector<float>{box.lo.x, box.lo.y, box.lo.z, box.hi.x, box.hi.y, box.hi.z});
        r.clear(kClear, part, first, triangles + 1);
        r.clear(kClear, part, out.ends, buckets);
        r.barrier();
        const Push make = with(PointsParameters{first, points, normals, seed, bounds, perArea, bound});
        r.items(stage + " count", kPoints_COUNT, make, triangles);
        r.barrier();
        scan(stage, first, triangles + 1);
        r.items(stage + " points", kPoints, make, bound);
        r.barrier();
        const Push sort = with(HashParameters{out.ends, points, normals, out.points, out.normals, 0, out.perCell, bound, out.mask});
        r.items(stage + " hash", kHash_COUNT, sort, bound);
        r.barrier();
        scan(stage, out.ends, buckets);
        r.items(stage + " hash", kHash, sort, bound);
        r.barrier();
        r.back(mark);
        return out;
    }

    // surface.cpp.
    void measure() {
        r.items("triangles", kTris, with(NoParameters{}), data.triCount);
        r.barrier();
        const uint64_t before = r.mark();
        const uint32_t across = (W() + 15) / 16, tiles = across * ((H() + 15) / 16);
        const uint64_t ends = r.memory(uint64_t(tiles) * 4), list = r.memory(std::max<uint64_t>(1, pre.binned) * 4);
        r.clear(kClear, part, ends, tiles);
        r.barrier();
        r.items("tiles", kBin_COUNT, with(BinParameters{ends, list, across}), data.triCount);
        r.barrier();
        scan("tiles", ends, tiles);
        r.items("tiles", kBin, with(BinParameters{ends, list, across}), data.triCount);
        r.barrier();
        r.lap("triangles");
        r.texels("texels", kRaster, with(RasterParameters{ends, list, across}), W(), H());
        r.barrier();
        r.lap("texels");
        r.back(before);

        const Reach edge = EdgeReach(texel), broad = BroadReach(texel), enclosed = EnclosureReach(texel);
        const auto round = [&](const Cloud& c, const Spirv& shader, const std::string& stage, const Reach& reach, uint64_t a, uint64_t b) {
            r.texels(stage, shader, with(NeighboursParameters{c.ends, c.points, c.normals, a, b, c.perCell, reach.radius, c.mask}), W(), H());
            r.barrier();
            r.lap(stage);
            r.back(before);
        };
        const Cloud own = cloud("cloud", edge.spacing, edge.radius, data.seed ^ 0x51, in.clip);
        r.lap("clouds");
        round(own, kNeighbours, "edges", edge, data.maps[0], data.maps[1]);
        const Cloud ownBroad = cloud("cloud", broad.spacing, broad.radius, data.seed ^ 0x52, in.clip);
        r.lap("clouds");
        round(ownBroad, kNeighbours, "broad edges", broad, data.maps[2], 0);
        const Cloud near = cloud("cloud", enclosed.spacing, enclosed.radius, in.nearSeed, in.near);
        r.lap("clouds");
        round(near, kNeighbours_ENCLOSURE, "enclosure", enclosed, data.maps[3], 0);
        r.texels("contacts", kContact, with(ContactParameters{data.maps[4]}), W(), H());
        r.barrier();
        r.lap("contacts");
    }

    // The part's triangles for rays: a structure of the device's own, or the CPU's.
    void rays() {
        if (rayScene || in.reach <= 0)
            return;
        if (!g.rays) {
            if (pre.tris.empty())
                return;
            rayScene = r.upload(pre.nodes), rayTris = r.upload(pre.tris);
            return;
        }
        const uint32_t triangles = data.triCount;
        const uint64_t soup = r.memory(uint64_t(triangles) * 36);
        r.items("rays", kSoup, with(SoupParameters{soup}), triangles);
        r.barrier();
        VkAccelerationStructureGeometryKHR faces{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        faces.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        faces.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
        auto& t = faces.geometry.triangles = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR};
        t.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        t.vertexData.deviceAddress = soup;
        t.vertexStride = 12;
        t.maxVertex = triangles * 3 - 1;
        t.indexType = VK_INDEX_TYPE_NONE_KHR;
        uint64_t bottom = 0;
        build(faces, triangles, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, &bottom);
        VkAccelerationStructureInstanceKHR one{};
        one.transform.matrix[0][0] = one.transform.matrix[1][1] = one.transform.matrix[2][2] = 1;
        one.mask = 0xff;
        one.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        one.accelerationStructureReference = bottom;
        VkAccelerationStructureGeometryKHR parts{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        parts.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        parts.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
        parts.geometry.instances = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR};
        parts.geometry.instances.data.deviceAddress = r.upload(std::vector<VkAccelerationStructureInstanceKHR>{one});
        build(parts, 1, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, &rayScene);
        r.lap("rays' triangles");
    }
    void build(const VkAccelerationStructureGeometryKHR& geometry, uint32_t count, VkAccelerationStructureTypeKHR type, uint64_t* reference) {
        VkAccelerationStructureBuildGeometryInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        info.type = type;
        info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        info.geometryCount = 1;
        info.pGeometries = &geometry;
        VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        g.vk.GetAccelerationStructureBuildSizesKHR(g.handle, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &count, &sizes);
        const uint64_t at = r.memory(sizes.accelerationStructureSize, 256);
        const uint64_t mark = r.mark();
        info.scratchData.deviceAddress = r.memory(sizes.buildScratchSize, g.scratchAlignment);
        if (r.dry())
            *reference = at;
        else {
            r.whole();
            info.dstAccelerationStructure = r.structure(at, sizes.accelerationStructureSize, type, reference);
            const VkAccelerationStructureBuildRangeInfoKHR range{count, 0, 0, 0};
            const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
            g.vk.CmdBuildAccelerationStructuresKHR(r.commands(), 1, &info, &ranges);
        }
        r.barrier();
        r.back(mark);
    }

    // The generators' stages (plan.hpp).
    void generate() {
        const Material::Impl& m = pre.m;
        const BakeOptions& options = in.options;
        // (first: they stay for all the generators)
        for (const Material::Impl::Generator& gen : m.generators)
            if ((gen.type == "exposure" || gen.type == "flow") && !(options.neutral && Material::Impl::Placed(gen)))
                rays();
        for (size_t i = 0; i < m.generators.size(); ++i) {
            const Material::Impl::Generator& gen = m.generators[i];
            const Prepared::Generator& p = pre.generators[i];
            const uint64_t own = data.maps[p.map], neutral = p.tainted ? data.neutral[p.map] : 0;
            const uint64_t mark = r.mark();
            const std::string stage = gen.type;
            if (gen.type == "scratches") {
                scratches(gen, p, own, false);
                if (neutral)
                    scratches(gen, p, neutral, true);
            } else if (gen.type == "flecks") {
                flecks(gen, p, own, false, options.neutral && p.placed);
                if (neutral)
                    flecks(gen, p, neutral, true, p.placed);
            } else if (gen.type == "blur") {
                blur(gen, p, own, false);
                if (neutral)
                    blur(gen, p, neutral, true);
            } else if (options.neutral && p.placed) {
                r.clear(kClear, part, own, N());
                if (SecondMap(gen.type))
                    r.clear(kClear, part, data.maps[p.map + 1], N());
            } else if (gen.type == "branches") {
                branches(p, own, data.maps[p.map + 1], false);
                if (neutral)
                    branches(p, neutral, data.neutral[p.map + 1], true);
            } else if (gen.type == "flow") {
                flow(gen, p, own, data.maps[p.map + 1], false);
                if (neutral)
                    flow(gen, p, neutral, data.neutral[p.map + 1], true);
            } else if (gen.type == "facing") {
                const Vec3 d = Normalised(DirectionOf(gen, options));
                r.texels("facing", kFacing, with(FacingParameters{own, d, gen.side}), W(), H());
            } else if (gen.type == "exposure")
                exposure(gen, own);
            else
                throw GpuError("a generator the shaders don't know: " + gen.type);
            r.barrier();
            r.lap(stage);
            r.back(mark);
        }
    }

    // What pieces and flecks cover of each texel, added up at `covers`, as a map in its place: to `most` 1024ths.
    void keepCover(const char* name, uint64_t covers, uint32_t most) {
        r.barrier();
        r.texels(name, kCovered, with(CoveredParameters{covers, most}), W(), H());
    }
    void scratches(const Material::Impl::Generator& gen, const Prepared::Generator& p, uint64_t to, bool neutral) {
        // The same steps as DrawScratches (generators.cpp).
        const ScratchSet set = ScratchesOf(data.seed, p.amount, N(), texel, in.options.tile);
        r.clear(kClear, part, to, N());
        r.barrier();
        r.items("scratches", spirv(p.shader), With(partFor(p.shader), ScratchParameters{to, set.stream, set.sweep, gen.width, set.candidates, neutral}), set.candidates, 16);
        keepCover("scratches' cover", to, 1024);
    }
    void branches(const Prepared::Generator& p, uint64_t to, uint64_t covers, bool neutral) {
        // The same steps as DrawBranches (generators.cpp).
        const shared::BranchKind& kind = p.branches.kind;
        const BranchSet set = BranchesOf(data.seed, p.branches, N(), texel);
        r.clear(kClear, part, to, N()), r.clear(kClear, part, covers, N());
        if (!set.trees)
            return;
        BranchParameters by{};
        by.kind = r.upload(std::vector<shared::BranchKind>{kind}), by.stream = set.stream, by.reached = to, by.covers = covers;
        by.steps = r.memory(uint64_t(set.trees) * set.strokes * 4), by.lines = r.memory(N() * 4);
        by.trees = set.trees, by.neutral = neutral;
        for (const auto& [shader, map] : {std::pair{&p.flaws, &by.flaws}, {&p.speeds, &by.speeds}})
            if (!shader->code.empty()) {
                *map = r.memory(N() * 4);
                r.texels("branches' surface", spirv(*shader), With(partFor(*shader), SourceParameters{*map, neutral}), W(), H());
                r.barrier();
                gutter(*map, 0);
            }
        const uint32_t ends[4] = {0, 1, 1u + kind.splits, uint32_t(set.strokes)};   // the stems, the branches, the twigs
        for (int level = 0; level < 3; ++level) {
            by.first = set.trees * ends[level], by.count = set.trees * (ends[level + 1] - ends[level]);
            if (!by.count)
                continue;
            r.clear(kClear, part, by.lines, N());
            r.barrier();
            const std::pair<const char*, const Shader*> steps[] = {{"branch lines", &p.shader}, {"branch stops", &p.stops}, {"branches", &p.drawn}};
            for (const auto& [name, shader] : steps) {
                r.items(name, spirv(*shader), With(partFor(p.shader), by), by.count, 16);
                r.barrier();
            }
        }
        keepCover("branches' cover", covers, 2048);
    }
    void flecks(const Material::Impl::Generator& gen, const Prepared::Generator& p, uint64_t to, bool neutral, bool still) {
        const Vec3 d = still ? Vec3{} : Normalised(DirectionOf(gen, in.options));
        const uint64_t kind = r.upload(std::vector<shared::FleckKind>{{p.amount, gen.sizeMin, gen.sizeMax, gen.smear, d}});
        r.clear(kClear, part, to, N());
        r.barrier();
        r.texels("flecks", spirv(p.shader), With(partFor(p.shader), FleckParameters{to, kind, neutral}), W(), H());
        keepCover("flecks' cover", to, 1024);
    }
    // The texels inside their faces in buckets, with a value each (0: their numbers).
    Cloud texelGrid(float radius, uint64_t values, bool normals) {
        Cloud out;
        const float each = std::max(1.0f, (radius / texel) * (radius / texel) / 4);
        const uint32_t n = static_cast<uint32_t>(N()), buckets = std::bit_ceil(std::max(16u, static_cast<uint32_t>(n / each)));
        out.mask = buckets - 1;
        out.perCell = shared::PerCell(radius);
        out.ends = r.memory(uint64_t(buckets) * 4);
        out.points = r.memory(N() * sizeof(TexelPoint));
        out.normals = normals ? r.memory(N() * 12) : 0;
        r.clear(kClear, part, out.ends, buckets);
        r.barrier();
        const Push sort = with(HashParameters{out.ends, data.position, data.normal, out.points, out.normals, values, out.perCell, n, out.mask});
        r.items("grid", kHash_COUNT_TEXELS, sort, n);
        r.barrier();
        scan("grid", out.ends, buckets);
        r.items("grid", kHash_TEXELS_IN, sort, n);
        r.barrier();
        return out;
    }
    void blur(const Material::Impl::Generator& gen, const Prepared::Generator& p, uint64_t to, bool neutral) {
        const uint64_t mark = r.mark();
        const uint64_t values = r.memory(N() * 4);
        r.texels("blur source " + pre.m.name, spirv(p.shader), With(partFor(p.shader), SourceParameters{values, neutral}), W(), H());
        r.barrier();
        const float radius = std::max(gen.radius, texel * 0.75f);
        const Cloud grid = texelGrid(radius, values, true);
        r.lap("blur grid");
        r.texels(std::format("blur {:.4f}", radius / texel), kBlur, with(BlurParameters{grid.ends, grid.points, grid.normals, values, to, grid.perCell, radius, grid.mask}),
                 W(), H());
        r.barrier();
        gutter(to, 0);
        r.back(mark);
    }
    void gutter(uint64_t a, uint64_t b) {
        const uint64_t mark = r.mark();
        const uint64_t set = r.memory(N() * 4);
        for (uint32_t ring = 0; ring <= uint32_t(kGutter) + 1; ++ring) {
            r.texels("gutter", kGutterFill, with(GutterParameters{set, a, b, ring}), W(), H());
            r.barrier();
        }
        r.back(mark);
    }
    void exposure(const Material::Impl::Generator& gen, uint64_t to) {
        const Vec3 direction = Normalised(DirectionOf(gen, in.options));
        const bool round = gen.direction == "normal";
        const float lift = std::max(0.0003f, texel * 0.5f);
        r.texels(std::format("exposure {}", gen.rays), g.rays && rayScene ? kExposure_RAYS : kExposure,
                 with(ExposureParameters{to, rayScene, rayTris, r.upload(RaysOf(direction, round, gen.cone, gen.rays)), lift, gen.reach, static_cast<uint32_t>(gen.rays), round}), W(), H(), Always, 65536);
    }
    void flow(const Material::Impl::Generator& gen, const Prepared::Generator& p, uint64_t wet, uint64_t deposit, bool neutral) {
        const uint64_t mark = r.mark();
        const Vec3 up = gen.direction.empty() ? Normalised(in.options.weathering.up) : Normalised(DirectionOf(gen, in.options)) * -1;
        const FlowReach reach = ReachOf({.width = gen.width, .spread = gen.spread}, texel);
        const Cloud grid = texelGrid(reach.most, 0, false);
        const uint64_t water = r.memory(N() * 16);
        r.clear(kClear, part, water, N() * 4);
        r.barrier();
        const uint64_t kind = r.upload(std::vector<shared::FlowKind>{{up, gen.seeds, gen.length, reach.trail, reach.pool, gen.meander}});
        const Push run = With(partFor(p.shader), FlowParameters{kind, grid.ends, grid.points, water, rayScene, rayTris, grid.perCell, grid.mask, neutral});
        r.texels("flow " + pre.m.name, spirv(p.shader), run, W(), H(), Always, 16384);
        r.barrier();
        r.texels("dried", kDried, with(DriedParameters{water, wet, deposit}), W(), H());
        r.barrier();
        gutter(wet, deposit);
        r.back(mark);
    }

    // bake.cpp's steps 3 and 4, the fill and the 8 bits.
    void shade(Outputs& out) {
        const Material::Impl& m = pre.m;
        const uint64_t N = this->N();
        data.albedo16 = r.memory(N * 8), data.rough16 = r.memory(N * 8);
        const uint64_t normal16 = pre.hasHeight ? r.memory(N * 8) : 0;
        if (pre.hasHeight)
            data.height = r.memory(N * 4);
        if (pre.extra)
            data.extra16 = r.memory(N * 8);
        if (pre.split) {
            data.vAlbedo16 = r.memory(N * 8), data.vRough16 = r.memory(N * 8);
            if (pre.hasHeight)
                data.vHeight = r.memory(N * 4);
            if (pre.extra)
                data.vExtra16 = r.memory(N * 8);
            if (m.mask.on)
                data.placement = r.memory(N * 4);
        }
        if (pre.hasHeight && in.options.height) {
            out.height = r.copied(data.height, N * 4);
            if (pre.split)
                out.vHeight = r.copied(data.vHeight, N * 4);
        }
        const Push draw = With(partFor(pre.material), NoParameters{});
        r.texels(std::format("material {} {}{}{}", m.name, pre.graph.detailed, pre.graph.fine, pre.graph.masked), spirv(pre.material), draw, W(), H(), Always, 65536);
        r.barrier();
        r.lap("material");

        // The texels no face covers: which are, level by level; then image by image.
        uint64_t smaller = 1;
        for (uint32_t w = W(), h = H(); w > 1 || h > 1;)
            w = (w + 1) / 2, h = (h + 1) / 2, smaller += uint64_t(w) * h;
        const uint64_t covers = r.memory(smaller * 4), pyramid = r.memory(smaller * 16);
        bool first = true;
        const auto fill = [&](uint64_t image, const Recording::Out& to, bool srgb, Condition when) {
            down(image, false, 0, W(), H(), pyramid, covers, first, when);
            first = false;
            r.texels("fill", kFill, with(FillParameters{pyramid, covers, to.address, srgb}), W(), H(), when);
            r.barrier();
        };
        fill(data.albedo16, out.albedo, true, Always);
        fill(data.rough16, out.rough, false, Always);
        if (pre.extra)
            fill(data.extra16, out.extra, false, Always);
        const auto normals = [&](uint64_t height, const Recording::Out& to, uint64_t compare, Condition when) {
            r.texels("normals", kNormal, with(NormalParameters{height, to.address, normal16, compare}), W(), H(), when);
            r.barrier();
        };
        if (pre.hasHeight) {
            normals(data.height, out.normal, 0, Always);
            fill(normal16, out.normal, false, Always);
        }
        r.lap("fill");
        if (pre.split) {
            const auto when = [&](Condition c) {
                r.run(kCondition, with(ConditionParameters{r.indirect(c), static_cast<uint32_t>(c), kIndirect}), 1);
                r.barrier();
            };
            if (pre.hasHeight) {
                when(Reached);
                normals(data.vHeight, out.vNormal, out.normal.address, Reached);
            }
            when(Differs);
            fill(data.vAlbedo16, out.vAlbedo, true, Differs);
            fill(data.vRough16, out.vRough, false, Differs);
            if (pre.extra)
                fill(data.vExtra16, out.vExtra, false, Differs);
            if (pre.hasHeight)
                fill(normal16, out.vNormal, false, Differs);
            r.lap("variant");
            if (m.mask.on) {
                when(Placed);
                const uint32_t w = out.halfWidth, h = out.halfHeight;
                const uint64_t half = r.memory(uint64_t(w) * h * 4), charts = r.memory(uint64_t(w) * h * 4), set = r.memory(uint64_t(w) * h * 4);
                r.texels("half", kHalf_mean, with(HalfParameters{half, charts, set, 0}), w, h, Placed);
                r.barrier();
                for (uint32_t round = 1; round <= 8; ++round) {
                    r.texels("half", kHalf_spread, with(HalfParameters{half, charts, set, round}), w, h, Placed);
                    r.barrier();
                }
                down(half, true, set, w, h, pyramid, covers, true, Placed);
                r.texels("fill", kHalf_bytes, with(HalfBytesParameters{half, set, pyramid, covers, out.placement.address, w, h}), w, h, Placed);
                r.barrier();
                r.lap("placement mask");
            }
        }
    }
    // An image's smaller ones, one after the other: which texels of them are covered too, if `marks`. `one`: of a number a texel, else of
    // four halves (and what is smaller of four floats, so nothing is lost on the way).
    void down(uint64_t image, bool one, uint64_t set, uint32_t w, uint32_t h, uint64_t pyramid, uint64_t covers, bool marks, Condition when) {
        bool top = true;
        uint64_t from = image, fromSet = set, at = 0;
        while (w > 1 || h > 1) {
            const uint64_t to = pyramid + at * (one ? 4 : 16), toSet = covers + at * 4;
            r.texels("smaller", one ? kPyramid_ONE : top ? kPyramid_HALVES : kPyramid, with(PyramidParameters{from, to, fromSet, marks ? toSet : 0, w, h}), (w + 1) / 2, (h + 1) / 2, when);
            r.barrier();
            w = (w + 1) / 2, h = (h + 1) / 2;
            at += uint64_t(w) * h;
            from = to, fromSet = toSet, top = false;
        }
    }

    static Spirv spirv(const Shader& s) { return {s.code.data(), s.code.size()}; }
};

Image ImageFrom(const Recording& r, const Recording::Out& o, uint32_t w, uint32_t h) {
    const uint8_t* from = r.read(o);
    return {w, h, std::vector<uint8_t>(from, from + o.size)};
}

Textures BakeWith(const std::shared_ptr<Device>& device, const PartInput& in) {
    Device& g = *device;
    StageTimer timer{in.name};
    const uint32_t W = in.atlas.width, H = in.atlas.height;
    if (!W || !H || in.mesh.indices.empty() || in.atlas.charts.empty())
        throw GpuError("nothing laid out");
    const Prepared pre = Prepare(g, in);
    uint64_t device0, upload0, readback0;
    {
        Recording dry(g, nullptr);
        Recorder(dry, g, in, pre).record(0);
        const uint64_t uploads = dry.uploadSize;
        device0 = dry.deviceSize + (g.uploadIsLocal ? 0 : uploads + 256), upload0 = uploads, readback0 = dry.readbackSize;
    }
    // The shaders, before a slot is taken: a new material's are made while other parts bake.
    g.pipeline(pre.material.code.data(), pre.material.code.size());
    for (const Prepared::Generator& gen : pre.generators)
        if (!gen.shader.code.empty())
            g.pipeline(gen.shader.code.data(), gen.shader.code.size());
    timer.lap("gpu:prepare");
    struct Held {
        Device& g;
        Slot& slot;
        ~Held() { g.give(slot); }
    } held{g, g.take(device0, upload0, readback0)};
    timer.lap("gpu:memory");
    Recording r(g, &held.slot);
    r.covers(in.atlas);
    const Outputs out = Recorder(r, g, in, pre).record(upload0);
    timer.lap("gpu:record");
    g.submit(held.slot, kSeconds);
    timer.lap("gpu:run");
    r.times(in.name, timer.on);

    FlagData flags;
    std::memcpy(&flags, r.read(out.flags), sizeof flags);
    Textures t;
    t.albedo = ImageFrom(r, out.albedo, W, H);
    t.pbr = ImageFrom(r, out.rough, W, H);
    t.masks = ImageFrom(r, out.mask, W, H);
    if (pre.hasHeight)
        t.normal = ImageFrom(r, out.normal, W, H);
    if (pre.extra)
        t.extra = ImageFrom(r, out.extra, W, H);
    if (flags.variant) {
        t.variantAlbedo = ImageFrom(r, out.vAlbedo, W, H);
        t.variantPbr = ImageFrom(r, out.vRough, W, H);
        if (pre.hasHeight)
            t.variantNormal = ImageFrom(r, out.vNormal, W, H);
        if (pre.extra)
            t.variantExtra = ImageFrom(r, out.vExtra, W, H);
    }
    if (flags.placement && flags.placed8)
        t.placementMask = ImageFrom(r, out.placement, out.halfWidth, out.halfHeight);
    if (out.height.size) {
        const auto heights = [&](const Recording::Out& o) {
            std::vector<float> to(o.size / 4);
            if (o.size)
                std::memcpy(to.data(), r.read(o), o.size);
            return to;
        };
        const std::vector<float> own = heights(out.height), variant = heights(flags.variant ? out.vHeight : Recording::Out{});
        std::vector<uint8_t> valid(own.size());
        for (size_t i = 0; i < own.size(); ++i)
            valid[i] = own[i] < 1e29f;   // (material.comp's kNoHeight)
        detail::KeepHeights(t, own, variant, valid, W, H);
    }
    timer.lap("gpu:read");
    return t;
}

void SayOnce(const std::string& what) {
    static std::mutex mutex;
    static std::map<std::string, bool> said;
    std::lock_guard<std::mutex> lock(mutex);
    if (!said.contains(what) && said.size() < 8) {
        said[what] = true;
        std::fprintf(stderr, "patina: baked on the CPU: %s\n", what.c_str());
    }
}

std::atomic<bool> s_use{true};   // (UseDevice)
std::atomic<uint64_t> s_done{0};   // (BakesDone)

// Bakes go beside each other; one that was at work when the device failed goes again with no other beside it, which
// tells whose doing it was.
class Turns {
public:
    void enter(bool alone) {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_waiting += alone;
        m_free.wait(lock, [&] { return !m_alone && (alone ? m_in == 0 : m_waiting == 0); });
        m_waiting -= alone;
        m_alone = alone;
        ++m_in;
    }
    void leave() {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_alone = false;
            --m_in;
        }
        m_free.notify_all();
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_free;
    int m_in = 0, m_waiting = 0;
    bool m_alone = false;
};
Turns s_turns;

// The parts that failed the device by themselves. Other programs at work on the card may have been the reason, so each has
// another try once the device has done some more bakes, more of them each time; after the third it is the CPU's for good.
struct Failures {
    int count = 0;
    uint64_t again = 0;   // the bakes done by then (BakesDone)
    std::string what;
};
constexpr int kMostFailures = 3;
constexpr uint64_t kRest = 16;   // bakes
std::mutex s_failuresMutex;
std::map<std::string, Failures> s_failures;
std::string KeyOf(const PartInput& in) {
    return std::format("{} {} {} {}", in.name ? in.name : "", in.mesh.indices.size(), in.atlas.width, in.atlas.height);
}

} // namespace

std::optional<Textures> Bake(const PartInput& in, std::string& why) {
    const char* env = std::getenv("PATINA_DEVICE");
    const std::string want = env ? env : "";
    const bool only = want.starts_with("gpu");
    if (want == "cpu" || (want.empty() && !s_use))
        return std::nullopt;
    if (in.options.masksAsAlbedo) {
        why = "the masks shown as the albedo are worked out there alone";
        SayOnce(why);
        return std::nullopt;
    }
    const char* name = in.name && *in.name ? in.name : "a part";
    const std::string key = KeyOf(in);
    {
        std::lock_guard<std::mutex> lock(s_failuresMutex);
        if (const auto f = s_failures.find(key); f != s_failures.end() && (f->second.count >= kMostFailures || s_done < f->second.again)) {
            why = "this part failed the device before: " + f->second.what;
            if (only)
                throw GpuError(why);
            return std::nullopt;
        }
    }
    for (const bool alone : {false, true}) {
        struct Turn {
            explicit Turn(bool alone) { s_turns.enter(alone); }
            ~Turn() { s_turns.leave(); }
        } turn(alone);
        std::shared_ptr<Device> device;
        try {
            device = Device::Open();
        } catch (const GpuError& e) {
            if (only)
                throw;
            why = e.what();
            SayOnce(why);
            return std::nullopt;
        }
        try {
            Textures t = BakeWith(device, in);
            t.by = "vulkan";
            Device::Worked();
            ++s_done;
            std::lock_guard<std::mutex> lock(s_failuresMutex);
            s_failures.erase(key);
            return t;
        } catch (const DeviceFailed& e) {
            Device::Failed(device);
            if (!alone && !e.alone) {
                std::fprintf(stderr, "patina: %s: %s with other bakes at work: again alone\n", name, e.what());
                continue;
            }
            why = e.what();
            bool last;
            {
                std::lock_guard<std::mutex> lock(s_failuresMutex);
                Failures& f = s_failures[key];
                f.what = why;
                f.again = s_done + (kRest << f.count);
                last = ++f.count >= kMostFailures;
            }
            if (only)
                throw;
            std::fprintf(stderr, "patina: %s baked on the CPU, now and %s: %s with no other bake at work\n", name, last ? "later" : "for a while", e.what());
            return std::nullopt;
        } catch (const GpuError& e) {   // (this part's alone: each is named)
            why = e.what();
            if (only)
                throw;
            std::fprintf(stderr, "patina: %s baked on the CPU: %s\n", name, e.what());
            return std::nullopt;
        }
    }
    return std::nullopt;
}

void UseDevice(bool use) { s_use = use; }
void ReleaseMemory() { Device::ReleaseMemory(); }
void Close() { Device::Close(); }

uint32_t BakesAtOnce() {
    const char* env = std::getenv("PATINA_DEVICE");
    if (env && *env ? !std::strcmp(env, "cpu") : !s_use)
        return 1;
    try {
        Device::Open();
    } catch (const GpuError&) {   // (the first bake says why)
        return 1;
    }
    return kSlots;
}

uint64_t BakesDone() { return s_done; }
void SetPace(double submission, double idle) {
    s_pace.submission = submission > 0 ? submission : 0;
    Device::Idle(submission > 0 ? std::max(0.0, idle) : -1);
}
void DispatchGroups(uint32_t groups) { s_pace.fixed = groups; }
void FailNext(Failure what, bool forget) {
    if (forget) {
        std::lock_guard<std::mutex> lock(s_failuresMutex);
        s_failures.clear();
    }
    Device::FailNext(what, forget);
}

} // namespace patina::gpu
