#pragma once

// A Vulkan device of Patina's own, for compute alone, at a low priority: opened when first asked for (the loader too,
// so nothing links to it). Every failure is a GpuError: the part is then baked on the CPU.

#include "blocks.hpp"
#include "gpu.hpp"

#include <vulkan/vulkan_core.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace patina::gpu {

struct GpuError : std::runtime_error {
    using std::runtime_error::runtime_error;
};
// The device itself is lost or stuck, not only this part too much for it.
struct DeviceFailed : GpuError {
    using GpuError::GpuError;
    bool alone = false;    // no other bake was at work on it: this one's doing
    bool gaveUp = false;   // only this bake took too long; the device goes on with the others
};

#define PATINA_VK_INSTANCE(X)                                                                                               \
    X(DestroyInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties2) X(GetPhysicalDeviceFeatures2)             \
    X(GetPhysicalDeviceMemoryProperties) X(GetPhysicalDeviceQueueFamilyProperties) X(EnumerateDeviceExtensionProperties)     \
    X(CreateDevice) X(GetDeviceProcAddr)
#define PATINA_VK_DEVICE(X)                                                                                                 \
    X(DestroyDevice) X(DeviceWaitIdle) X(GetDeviceQueue) X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements)     \
    X(GetBufferDeviceAddress) X(AllocateMemory) X(FreeMemory) X(BindBufferMemory) X(MapMemory)                               \
    X(InvalidateMappedMemoryRanges) X(CreateShaderModule) X(DestroyShaderModule) X(CreatePipelineLayout)                     \
    X(DestroyPipelineLayout) X(CreatePipelineCache) X(DestroyPipelineCache) X(CreateComputePipelines) X(DestroyPipeline)     \
    X(CreateCommandPool) X(DestroyCommandPool) X(ResetCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer)           \
    X(EndCommandBuffer) X(CreateFence) X(DestroyFence) X(ResetFences) X(WaitForFences) X(GetFenceStatus) X(QueueSubmit) X(CreateQueryPool)     \
    X(DestroyQueryPool) X(GetQueryPoolResults) X(CmdResetQueryPool) X(CmdWriteTimestamp) X(CmdPipelineBarrier)               \
    X(CmdBindPipeline) X(CmdPushConstants) X(CmdDispatch) X(CmdDispatchIndirect) X(CmdCopyBuffer)
// (only where rays are: null else)
#define PATINA_VK_RAYS(X)                                                                                                   \
    X(CreateAccelerationStructureKHR) X(DestroyAccelerationStructureKHR) X(GetAccelerationStructureBuildSizesKHR)            \
    X(GetAccelerationStructureDeviceAddressKHR) X(CmdBuildAccelerationStructuresKHR)

struct Functions {
#define X(name) PFN_vk##name name = nullptr;
    PATINA_VK_INSTANCE(X) PATINA_VK_DEVICE(X) PATINA_VK_RAYS(X)
#undef X
};

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    uint64_t address = 0;
    uint8_t* mapped = nullptr;
};

constexpr size_t kSlots = 3;   // bakes in flight

// What a bake asks for, in order; its uploads are one piece.
struct Needs {
    std::vector<Blocks::Asked> device, readback;
    uint64_t upload = 0;
};
constexpr uint64_t kDeviceBlock = 32ull << 20, kReadbackBlock = 8ull << 20;   // (or one piece that is larger)

enum class Memory { Device, Upload, Readback };

// What a bake in flight works with: kept for the next one.
struct Slot {
    std::vector<Buffer> device, readback;
    Buffer upload;
    VkCommandPool pool = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> commands;   // one for each submission; the last bake had `used` of them
    uint32_t used = 0;
    VkQueryPool queries = VK_NULL_HANDLE;
    std::vector<std::pair<uint32_t, uint32_t>> stamps;   // each submission's first and last of the queries
    VkFence fence = VK_NULL_HANDLE;
    bool busy = false;
    // Given up while a submission was still at work: everything it uses stays as it is until that is done. left: the bake is
    // gone, so the slot can then go to another (take).
    bool abandoned = false, left = false;
    std::chrono::steady_clock::time_point abandonedAt;
    std::vector<VkAccelerationStructureKHR> structures;   // what the bake would have freed
    bool company = false;   // another bake was at work on the device while this one was
};

constexpr uint32_t kQueries = 8192;

class Device {
public:
    // The one device, opened if it isn't. Throws GpuError if there is none (and from then on, at once).
    static std::shared_ptr<Device> Open();
    // The device failed a bake (lost, or stuck): not used again; the next bake opens another, unless several failed one
    // after the other with no bake done between them. `gaveUp`: a bake was only over its time, and the device is kept.
    static void Failed(const std::shared_ptr<Device>& device, bool gaveUp);
    // A bake was done on it.
    static void Worked();
    // The memory kept between bakes given back.
    static void ReleaseMemory();
    // Closed, once the bakes at work are done with it; the next bake opens another.
    static void Close();
    // How long the card is left alone between two submissions, in ns, the bakes' beside each other included; less than 0: not at
    // all, and bakes don't take turns. Heeded from the next submission on.
    static void Idle(double ns);
    // The memory the host allows, in bytes (0: as much as Patina takes by itself). At a pace, a part that needs more isn't baked here.
    static void MostMemory(uint64_t bytes);
    // The longest submission since it was last asked to `restart`, in ns, by the card's own clock.
    static double LongestSubmission(bool restart);
    // For the tests: forgets the failures so far and the device (if `forget`), and has the next bake meet `what`.
    static void FailNext(Failure what, bool forget);

    Device();
    ~Device();
    Device(const Device&) = delete;

    Functions vk;
    VkDevice handle = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;   // push constants alone
    std::string name;
    bool rays = false, atomics64 = false;
    bool uploadIsLocal = false, readbackIsLocal = false;   // memory shared with the CPU is the device's own
    float nsPerTick = 1;
    uint32_t scratchAlignment = 256;
    uint64_t largestBuffer = 0, largestPart = 0;

    void check(VkResult result, const char* what) const;
    // A slot with room for all that; waits while others are at work and there is no room beside them.
    Slot& take(const Needs& needs);
    void give(Slot& slot);
    // The pipeline of a shader (by what it is: made once, by whoever asks first; only those who need that one wait for it).
    VkPipeline pipeline(const uint32_t* code, size_t words);
    // Its command buffers, one after the other: each is submitted once the one before is done. Throws if one isn't done in
    // `seconds` from when those of other bakes ahead of it are; the rest are then never submitted, and the other bakes go on.
    void submit(Slot& slot, double seconds);

private:
    void create();
    void createInstance();
    const char* chooseCard();
    void openCard(const char* priorityExtension);
    void chooseMemory();
    void wait(Slot& slot, double seconds);
    void waitFor(Slot& slot, uint64_t number, double seconds);
    size_t aheadOf(uint64_t number);
    bool reclaim();
    void abandon(Slot& slot);
    void destroy();
    void allocate(Buffer& b, uint64_t size, Memory kind);
    void release(Buffer& b);
    // What the slot holds given back, a block at a time, the card left alone between them at a pace; until `enough` says so.
    void releaseMemory(Slot& slot, const std::function<bool()>& enough);
    uint64_t budget() const;
    void noteLength(const Slot& slot, uint32_t submission) const;

    void* m_loader = nullptr;
    VkInstance m_instance = VK_NULL_HANDLE;
    VkPhysicalDevice m_physical = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties m_memory{};
    VkQueue m_queue = VK_NULL_HANDLE;
    uint32_t m_family = 0;
    uint64_t m_budget = 0;
    int m_memoryType[3] = {-1, -1, -1};
    bool m_coherent = true;   // the readback memory
    VkPipelineCache m_cache = VK_NULL_HANDLE;
    std::mutex m_queueMutex, m_turnMutex, m_slotMutex, m_pipelineMutex;
    std::condition_variable m_slotFree;
    std::vector<std::unique_ptr<Slot>> m_slots;
    std::vector<Slot*> m_atWork;   // submitted and not yet over; with m_failed, under m_queueMutex
    bool m_failed = false;
    // Submissions the device may still be at work on, in order. (A bake takes its own away; one given up is found done by
    // its fence.) Under m_queueMutex, as each slot's `abandoned` is.
    struct Running {
        uint64_t number;
        Slot* slot;
    };
    std::vector<Running> m_running;
    uint64_t m_submissions = 0;
    std::map<std::vector<uint32_t>, std::shared_future<VkPipeline>> m_pipelines;
};

} // namespace patina::gpu
