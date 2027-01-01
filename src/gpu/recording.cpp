#include "recording.hpp"

#include <algorithm>
#include <cstdio>
#include <set>

namespace patina::gpu {

namespace {

constexpr double kUntimed = 32;             // a stage not yet timed may take so much longer than thought: fewer go in a submission
constexpr double kCopyNsPerByte = 0.2;      // between two memories, at worst
constexpr double kEmptyTexelNs = 0.15;      // a texel no chart has
constexpr uint32_t kMostIndirectOfPass = 64;
constexpr double kLeastItemsToTry = 4000;   // of a stage not yet timed, for its first dispatch to be a short one
constexpr uint64_t kDryAddress = 1ull << 20;   // (not 0, which means none)

std::vector<uint64_t> SizesOf(const std::vector<Buffer>& blocks) {
    std::vector<uint64_t> out;
    for (const Buffer& b : blocks)
        out.push_back(b.size);
    return out;
}

} // namespace

Recording::Recording(Device& device, Slot* slot)
  : m_device(device), m_slot(slot), m_fullSpeed(!(s_pace.submissionNs > 0)),
    m_mostSubmissionNs(m_fullSpeed ? kFullSpeedSubmissionNs : s_pace.submissionNs.load()),
    m_memory(slot ? SizesOf(slot->device) : std::vector<uint64_t>{}, slot ? 0 : kDeviceBlock),
    m_readback(slot ? SizesOf(slot->readback) : std::vector<uint64_t>{}, slot ? 0 : kReadbackBlock) { }

Recording::~Recording() {
    if (m_slot && m_slot->abandoned) {   // (the device may still be reading them)
        m_slot->structures = std::move(m_structures);
        return;
    }
    for (VkAccelerationStructureKHR s : m_structures)
        m_device.vk.DestroyAccelerationStructureKHR(m_device.handle, s, nullptr);
}

// ---- Memory

uint64_t Recording::memory(uint64_t bytes, uint64_t align) {
    const Place at = m_memory.take(bytes, align);
    return (dry() ? kDryAddress : m_slot->device[at.block].address) + at.offset;
}

const Buffer& Recording::holds(uint64_t address) const {
    for (const Buffer& b : m_slot->device)
        if (address >= b.address && address < b.address + b.size)
            return b;
    throw GpuError("memory that is nowhere");
}

Needs Recording::needs() {
    Needs out{std::move(m_memory.asked()), std::move(m_readback.asked()), uploadSize};
    if (!m_device.uploadIsLocal)
        out.device.front().bytes = uploadSize;   // (begin()'s copy)
    return out;
}

uint64_t Recording::upload(uint64_t bytes, void** written) {
    uploadSize = (uploadSize + 15) / 16 * 16;
    const uint64_t at = uploadSize;
    uploadSize += bytes;
    *written = dry() ? nullptr : m_slot->upload.mapped + at;
    return (dry() ? kDryAddress : m_device.uploadIsLocal ? m_slot->upload.address : m_uploadCopy) + at;
}

Place Recording::reserveReadback(uint64_t bytes) { return m_readback.take(bytes, 64); }

Recording::Output Recording::output(uint64_t bytes) {
    Output out{0, reserveReadback(bytes), bytes};
    out.address = m_device.readbackIsLocal ? (dry() ? kDryAddress : m_slot->readback[out.at.block].address) + out.at.offset : memory(bytes);
    if (!m_device.readbackIsLocal)
        m_copies.push_back(out);
    return out;
}

Recording::Output Recording::outputCopyOf(uint64_t address, uint64_t bytes) {
    const Output out{address, reserveReadback(bytes), bytes};
    m_copies.push_back(out);
    return out;
}

// ---- Commands

void Recording::begin(uint64_t uploadBytes) {
    if (!m_device.uploadIsLocal)
        m_uploadCopy = memory(uploadBytes, 256);
    constexpr uint64_t indirectBytes = sizeof(VkDispatchIndirectCommand) * kMostIndirect * kConditions;
    void* written;
    m_indirect = upload(indirectBytes, &written);
    m_indirectWritten = static_cast<VkDispatchIndirectCommand*>(written);
    if (dry())
        return;
    std::memset(written, 0, indirectBytes);
    m_device.check(m_device.vk.ResetCommandPool(m_device.handle, m_slot->pool, 0), "vkResetCommandPool");
    m_slot->used = 0;
    m_slot->stamps.clear();
    openCommands();
    m_device.vk.CmdResetQueryPool(commands(), m_slot->queries, 0, kQueries);
    stamp();
    if (!m_device.uploadIsLocal) {
        const Buffer& to = holds(m_uploadCopy);
        copy(m_slot->upload.buffer, 0, to.buffer, m_uploadCopy - to.address, uploadBytes);
    }
    barrier();
    lap("upload");
}

void Recording::end() {
    if (dry())
        return;
    for (const Output& o : m_copies) {
        const Buffer& from = holds(o.address);
        copy(from.buffer, o.address - from.address, m_slot->readback[o.at.block].buffer, o.at.offset, o.size);
    }
    lap("read back");
    VkMemoryBarrier seen{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    m_device.vk.CmdPipelineBarrier(commands(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &seen, 0, nullptr, 0, nullptr);
    closeCommands();
}

void Recording::openCommands() {
    if (m_slot->used == m_slot->commands.size()) {
        VkCommandBufferAllocateInfo more{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        more.commandPool = m_slot->pool;
        more.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        more.commandBufferCount = 1;
        VkCommandBuffer made = VK_NULL_HANDLE;
        m_device.check(m_device.vk.AllocateCommandBuffers(m_device.handle, &more, &made), "vkAllocateCommandBuffers");
        m_slot->commands.push_back(made);
    }
    ++m_slot->used;
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    m_device.check(m_device.vk.BeginCommandBuffer(commands(), &info), "vkBeginCommandBuffer");
    m_bound = VK_NULL_HANDLE;
    m_submissionNs = 0, m_submissionWaves = 0;
    m_slot->stamps.push_back({m_stampCount, m_stampCount});
}

void Recording::closeCommands() {
    m_device.check(m_device.vk.EndCommandBuffer(commands()), "vkEndCommandBuffer");
    m_slot->stamps.back().second = m_stampCount - 1;
}

void Recording::expect(const std::string& stage, const Expected& what) {
    if (dry())
        return;
    const double atWorst = what.timed || !m_fullSpeed ? what.ns : what.ns * kUntimed;
    const bool newStretch = m_closeStretch || (m_stretchNs > 0 && (stage != m_stage || m_stretchNs + what.ns > what.waveNs));
    bool wave = m_newWave || newStretch || stage != m_stage;
    // (one wave by itself may be as long again as its start: CutOf)
    const double most = std::max(m_mostSubmissionNs, !wave && m_submissionWaves == 1 && what.startNs > 0 ? what.startNs + what.waveNs : 0);
    if (m_submissionNs <= 0 || m_submissionNs + atWorst + (wave ? what.startNs : 0) <= most) {
        if (newStretch)
            stamp();
    } else {   // (what is recorded is done in the same order either way: a barrier holds for every submission before it)
        stamp();
        closeCommands();
        openCommands();
        stamp();
        wave = true;
    }
    m_submissionNs += atWorst + (wave ? what.startNs : 0), m_submissionWaves += wave;
    m_stretchNs += what.ns, m_stretchItems += what.items, m_stretchWaves += wave;
    m_stage = stage;
    m_newWave = m_closeStretch = false;
}

void Recording::expectUnknown() { expect("", {.ns = std::max(m_mostSubmissionNs, kGuessedDispatchNs)}); }

void Recording::barrier() {
    if (dry())
        return;
    VkMemoryBarrier all{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    m_device.vk.CmdPipelineBarrier(commands(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &all, 0, nullptr, 0, nullptr);
    m_newWave = true;
}

void Recording::copy(VkBuffer from, uint64_t fromAt, VkBuffer to, uint64_t toAt, uint64_t bytes) {
    const uint64_t atOnce = std::max<uint64_t>(1 << 16, static_cast<uint64_t>(m_mostSubmissionNs / kCopyNsPerByte) / 16 * 16);
    for (uint64_t at = 0; at < bytes; at += atOnce) {
        const VkBufferCopy piece{fromAt + at, toAt + at, std::min(atOnce, bytes - at)};
        expect("", {.ns = double(piece.size) * kCopyNsPerByte});
        m_device.vk.CmdCopyBuffer(commands(), from, to, 1, &piece);
    }
}

void Recording::bind(const Spirv& shader, const Push& push) {
    VkPipeline& pipeline = m_pipelines[shader.code];
    if (!pipeline)
        pipeline = m_device.pipeline(shader.code, shader.words);
    if (pipeline != m_bound)
        m_device.vk.CmdBindPipeline(commands(), VK_PIPELINE_BIND_POINT_COMPUTE, pipeline), m_bound = pipeline;
    m_device.vk.CmdPushConstants(commands(), m_device.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
}

void Recording::dispatch(const Spirv& shader, const Push& push, uint32_t x, uint32_t y) {
    if (dry())
        return;
    bind(shader, push);
    m_device.vk.CmdDispatch(commands(), x, y, 1);
}

void Recording::dispatchItems(const std::string& stage, const Spirv& shader, Push push, uint64_t count, uint32_t local) {
    if (dry() || !count)
        return;
    const Cost cost = s_pace.cost(stage, double(count), kFirstDispatchItems);
    const Cut cut = CutOf(cost, m_fullSpeed ? 0 : m_mostSubmissionNs);
    const uint32_t groups = static_cast<uint32_t>((count + local - 1) / local);
    // (waves of two lengths tell their start from their items' time)
    bool shorter = !cost.known && double(count) >= kLeastItemsToTry;
    for (uint32_t from = 0, x; from < groups; from += x) {
        push.firstGroup = from;
        x = std::min(s_pace.groups(cut.dispatchNs / cost.itemNs / local / (shorter ? 8 : 1), cost.known ? 1 : 16), groups - from);
        expect(stage, {double(local) * x, cost.itemNs * local * x, cost.startNs, cut.waveNs, cost.known});
        m_closeStretch = shorter, shorter = false;
        dispatch(shader, push, x);
        ++m_lapDispatches[m_laps.size()];
    }
}

void Recording::setCharts(const Atlas& atlas) {
    m_width = atlas.width, m_height = atlas.height;
    m_groupsAcross = (atlas.width + 7) / 8, m_groupsDown = (atlas.height + 7) / 8;
    const size_t stride = size_t(m_groupsAcross) + 1;
    m_coveredBefore.assign(stride * m_groupsDown, 0);
    for (const Atlas::Chart& c : atlas.charts)
        for (int y = c.y0 / 8; y < std::min<int>((c.y1 + 7) / 8, m_groupsDown); ++y)
            for (int x = c.x0 / 8; x < std::min<int>((c.x1 + 7) / 8, m_groupsAcross); ++x)
                m_coveredBefore[y * stride + x + 1] = 64;
    for (uint32_t y = 0; y < m_groupsDown; ++y)
        for (uint32_t x = 0; x < m_groupsAcross; ++x)
            m_coveredBefore[y * stride + x + 1] += m_coveredBefore[y * stride + x];
}

void Recording::dispatchTexels(const std::string& stage, const Spirv& shader, Push push, uint32_t w, uint32_t h, Condition when, double firstItems,
                               uint32_t firstRow, uint32_t rowsOf) {
    if (dry() || !w || !h)
        return;
    const uint32_t across = (w + 7) / 8, rows = std::min((h + 7) / 8, firstRow + std::min(rowsOf, 65536u));
    const Cost cost = s_pace.cost(stage, double(w) * h, firstItems);
    const Cut cut = CutOf(cost, m_fullSpeed ? 0 : m_mostSubmissionNs);
    const bool ofAtlas = w == m_width && h == m_height;
    const auto covered = [&](uint32_t row, uint32_t x0, uint32_t x1) {
        const size_t start = size_t(row) * (m_groupsAcross + 1);
        return ofAtlas ? double(m_coveredBefore[start + x1] - m_coveredBefore[start + x0]) : 64.0 * (x1 - x0);
    };
    const auto time = [&](double items, double groups) { return items * cost.itemNs + groups * 64 * kEmptyTexelNs; };

    const uint32_t leastRows = when == Always ? 1 : (rows + kMostIndirectOfPass - 1) / kMostIndirectOfPass;
    // (waves of two lengths tell their start from their items' time)
    bool shorter = !cost.known && when == Always && double(rows - firstRow) * across * 64 >= kLeastItemsToTry;
    for (uint32_t from = firstRow; from < rows;) {
        const double most = shorter ? cut.dispatchNs / 8 : cut.dispatchNs;
        uint32_t y = 0;
        double items = 0;
        while (from + y < rows) {
            const double row = covered(from + y, 0, across);
            const bool full = s_pace.fixedGroups ? y == s_pace.fixedGroups : y >= leastRows && time(items + row, double(across) * (y + 1)) > most;
            if (full)
                break;
            items += row, ++y;
        }
        if (when != Always) {
            push.firstGroup = from;
            dispatchIf(when, shader, push, across, y, {0, time(items, double(across) * y), cost.startNs, cut.waveNs, cost.known});
        } else
            for (uint32_t at = 0, x; at < across; at += x) {
                x = across - at;
                if (y == 1 && !s_pace.fixedGroups && time(items, across) > most) {   // (a row that is too much by itself)
                    x = 1;
                    while (at + x < across && time(covered(from, at, at + x + 1), x + 1) <= most)
                        ++x;
                }
                const double part = x == across ? items : covered(from, at, at + x);
                push.firstGroup = at << 16 | from;
                expect(stage, {part, time(part, double(x) * y), cost.startNs, cut.waveNs, cost.known});
                m_closeStretch = shorter && part > 0, shorter = shorter && !(part > 0);
                dispatch(shader, push, x, y);
                ++m_lapDispatches[m_laps.size()];
            }
        from += y;
    }
}

void Recording::dispatchIf(Condition when, const Spirv& shader, const Push& push, uint32_t x, uint32_t y, const Expected& what) {
    if (m_indirectCount[when] == kMostIndirect)
        throw GpuError("too many dispatches");
    expect("", what);
    const uint32_t at = when * kMostIndirect + m_indirectCount[when]++;
    m_indirectWritten[at] = {x, y, 1};
    bind(shader, push);
    const Buffer& buffer = m_device.uploadIsLocal ? m_slot->upload : holds(m_indirect);
    m_device.vk.CmdDispatchIndirect(commands(), buffer.buffer, m_indirect - buffer.address + at * sizeof(VkDispatchIndirectCommand));
    ++m_lapDispatches[m_laps.size()];
}

void Recording::clear(uint64_t part, uint64_t address, uint64_t words) {
    dispatchItems("clear", kClear, PushOf(part, ClearParameters{address, static_cast<uint32_t>(words), 0}), words);
}

VkAccelerationStructureKHR Recording::structure(uint64_t address, uint64_t size, VkAccelerationStructureTypeKHR type, uint64_t* reference) {
    VkAccelerationStructureCreateInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
    const Buffer& in = holds(address);
    info.buffer = in.buffer;
    info.offset = address - in.address;
    info.size = size;
    info.type = type;
    VkAccelerationStructureKHR out = VK_NULL_HANDLE;
    m_device.check(m_device.vk.CreateAccelerationStructureKHR(m_device.handle, &info, nullptr, &out), "vkCreateAccelerationStructureKHR");
    m_structures.push_back(out);
    VkAccelerationStructureDeviceAddressInfoKHR where{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
    where.accelerationStructure = out;
    *reference = m_device.vk.GetAccelerationStructureDeviceAddressKHR(m_device.handle, &where);
    return out;
}

// ---- Times

void Recording::stamp() {
    barrier();   // (without it a card may write the time before what comes ahead of it is done)
    if (!dry() && m_stampCount < kQueries)
        m_device.vk.CmdWriteTimestamp(commands(), VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_slot->queries, m_stampCount);
    if (m_stretchItems > 0)
        m_stretches.push_back({m_stage, m_stretchItems, m_stretchWaves, m_stampCount - 1});
    m_stretchNs = m_stretchItems = 0, m_stretchWaves = 0;
    ++m_stampCount;
}

void Recording::lap(const std::string& name) {
    if (dry())
        return;
    if (m_stampCount < kQueries)
        m_laps.push_back({name, m_stampCount});
    stamp();
}

void Recording::readTimes(const char* part, bool print) {
    const uint32_t count = std::min(m_stampCount, kQueries);
    Stamps stamps{std::vector<uint64_t>(count), m_device.nsPerTick};
    if (count < 2 || m_device.vk.GetQueryPoolResults(m_device.handle, m_slot->queries, 0, count, count * 8, stamps.ticks.data(), 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
        return;
    learnPace(stamps);
    if (print)
        printTimes(part, stamps);
}

void Recording::learnPace(const Stamps& stamps) const {
    std::map<std::string, std::vector<Pace::Wave>> waves;
    double all = 0;
    for (const Stretch& s : m_stretches)
        if (s.firstStamp + 1 < stamps.count()) {
            const double ns = stamps.ns(s.firstStamp, s.firstStamp + 1) + s.waves * s_pace.addedStartNs;
            waves[s.stage].push_back({s.items / s.waves, ns / s.waves});
            all += ns;
        }
    for (const auto& [stage, these] : waves)
        s_pace.learn(stage, these);
    s_pace.lastNs = all;
}

void Recording::printTimes(const char* part, const Stamps& stamps) const {
    const uint32_t count = stamps.count();
    std::set<uint32_t> opens;   // (between two submissions the card was somebody else's)
    for (size_t k = 1; k < m_slot->stamps.size(); ++k)
        opens.insert(m_slot->stamps[k].first);
    std::vector<double> submissions;
    double all = 0;
    uint32_t from = 0;
    for (uint32_t k = 1; k <= count; ++k)
        if (k == count || opens.contains(k)) {
            submissions.push_back(stamps.ns(from, k - 1) * 1e-6);
            all += submissions.back(), from = k;
        }
    std::sort(submissions.begin(), submissions.end());
    std::fprintf(stderr, "patina submissions %s %u: %.2f, half to %.2f, 9 of 10 to %.2f, longest %.2f\n", part, m_slot->used, all,
                 submissions[submissions.size() / 2], submissions[submissions.size() * 9 / 10], submissions.back());
    uint32_t k = 1;
    for (size_t lap = 0; lap < m_laps.size(); ++lap) {
        double took = 0;
        for (; k <= m_laps[lap].lastStamp && k < count; ++k)
            took += opens.contains(k) ? 0 : stamps.ns(k - 1, k);
        const auto dispatches = m_lapDispatches.find(lap);
        std::fprintf(stderr, "patina stage %s gpu.%s (%u dispatches) %.2f\n", part, m_laps[lap].name.c_str(),
                     dispatches == m_lapDispatches.end() ? 0 : dispatches->second, took * 1e-6);
    }
}

} // namespace patina::gpu
