#include "device.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <format>
#include <numeric>
#include <set>
#include <thread>
#include <tuple>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace patina::gpu {

namespace {

// A shader with every a * b + c in two steps, each rounded, as the CPU's code is compiled (-ffp-contract=off): a driver
// may join them otherwise, and gets other last bits. (GLSL's `precise`, for all of it.)
std::vector<uint32_t> Uncontracted(const uint32_t* code, size_t words) {
    enum { OpTypeFirst = 19, OpDecorate = 71, OpFNegate = 127, OpFAdd = 129, OpFSub = 131, OpFMul = 133, OpFDiv = 136,
           OpVectorTimesScalar = 142, OpDot = 148, NoContraction = 42 };
    std::set<uint32_t> marked;
    std::vector<uint32_t> marks;
    size_t types = 0;
    for (size_t at = 5; at < words && code[at] >> 16; at += code[at] >> 16) {
        const uint32_t op = code[at] & 0xffff;
        if (op == OpDecorate && code[at + 2] == NoContraction)
            marked.insert(code[at + 1]);
        else if (op >= OpTypeFirst && op <= 39 && !types)
            types = at;   // (the decorations end here)
        else if ((op == OpFNegate || op == OpFAdd || op == OpFSub || op == OpFMul || op == OpFDiv ||
                  (op >= OpVectorTimesScalar && op <= OpDot)) && marked.insert(code[at + 2]).second)
            marks.insert(marks.end(), {3u << 16 | OpDecorate, code[at + 2], NoContraction});
    }
    std::vector<uint32_t> out(code, code + words);
    out.insert(out.begin() + types, marks.begin(), marks.end());
    return out;
}

constexpr uint64_t kBudget = 1536ull << 20;   // the memory they take together, at most (a single big part may go over), unless the host says
constexpr uint64_t kLeastUpload = 1ull << 20;
constexpr uint32_t kPushSize = 112;
constexpr int kFailures = 6;                  // failures with no bake done between them, and no device is opened again
                                              // (three bakes at once, then each of them alone: 4)
constexpr std::chrono::milliseconds kLook{20};   // how often a bake looks whether one given up is off the device
constexpr std::chrono::seconds kStuck{20};       // for one given up to get off it

void* OpenLoader() {
#ifdef _WIN32
    return reinterpret_cast<void*>(LoadLibraryA("vulkan-1.dll"));
#else
    for (const char* name : {"libvulkan.so.1", "libvulkan.so"})
        if (void* p = dlopen(name, RTLD_NOW | RTLD_LOCAL))
            return p;
    return nullptr;
#endif
}
void* Symbol(void* loader, const char* name) {
#ifdef _WIN32
    return reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(loader), name));
#else
    return dlsym(loader, name);
#endif
}

std::mutex s_mutex;
std::shared_ptr<Device> s_device;
std::string s_none;      // why there is no device ("": not tried, or there is one)
int s_failures = 0;
std::atomic<double> s_idle{-1};   // ns (Idle)
std::atomic<uint64_t> s_mostMemory{0};
std::atomic<double> s_longest{0};   // ns
std::atomic<Failure> s_next{Failure::None};   // (tests)
bool Meets(Failure what) { return s_next.compare_exchange_strong(what, Failure::None); }

} // namespace

std::shared_ptr<Device> Device::Open() {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_device)
        return s_device;
    if (!s_none.empty())
        throw GpuError(s_none);
    try {
        s_device = std::make_shared<Device>();
    } catch (const std::exception& e) {
        s_none = e.what();
        throw GpuError(s_none);
    }
    return s_device;
}

void Device::Failed(const std::shared_ptr<Device>& device, bool gaveUp) {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_device != device)
        return;   // (another bake said so)
    const bool last = ++s_failures >= kFailures;
    if (!gaveUp || last)
        s_device.reset();
    if (last)
        s_none = "the device failed " + std::to_string(s_failures) + " times with no bake done between them";
}

void Device::Worked() {
    std::lock_guard<std::mutex> lock(s_mutex);
    s_failures = 0;
}

void Device::FailNext(Failure what, bool forget) {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (forget)
        s_device.reset(), s_none.clear(), s_failures = 0;
    s_next = what;
}

void Device::Close() {
    std::shared_ptr<Device> device;
    std::lock_guard<std::mutex> lock(s_mutex);
    device.swap(s_device);
}

void Device::ReleaseMemory() {
    std::shared_ptr<Device> device;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        device = s_device;
    }
    if (device) {
        std::lock_guard<std::mutex> lock(device->m_slotMutex);
        for (const auto& s : device->m_slots)
            if (!s->busy)
                device->releaseMemory(*s, [] { return false; });
    }
}

Device::Device() {
    try {
        create();
    } catch (...) {
        destroy();
        throw;
    }
}

Device::~Device() { destroy(); }

void Device::check(VkResult result, const char* what) const {
    if (result == VK_ERROR_DEVICE_LOST)
        throw DeviceFailed("the device was lost");
    if (result != VK_SUCCESS)
        throw GpuError(std::format("{} gave {}", what, static_cast<int>(result)));
}

void Device::create() {
    createInstance();
    const char* priorityExtension = chooseCard();
    openCard(priorityExtension);
    chooseMemory();

    VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, kPushSize};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &push;
    check(vk.CreatePipelineLayout(handle, &layoutInfo, nullptr, &layout), "vkCreatePipelineLayout");
    VkPipelineCacheCreateInfo cache{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    check(vk.CreatePipelineCache(handle, &cache, nullptr, &m_cache), "vkCreatePipelineCache");
}

void Device::createInstance() {
    m_loader = OpenLoader();
    if (!m_loader || Meets(Failure::NoDevice))
        throw GpuError("no Vulkan loader");
    const auto instanceProc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(Symbol(m_loader, "vkGetInstanceProcAddr"));
    const auto create = instanceProc ? reinterpret_cast<PFN_vkCreateInstance>(instanceProc(nullptr, "vkCreateInstance")) : nullptr;
    if (!create)
        throw GpuError("no Vulkan loader");
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = app.pEngineName = "Patina";
    app.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo instance{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance.pApplicationInfo = &app;
    check(create(&instance, nullptr, &m_instance), "vkCreateInstance");
#define X(name)                                                                                    \
    vk.name = reinterpret_cast<PFN_vk##name>(instanceProc(m_instance, "vk" #name));                \
    if (!vk.name)                                                                                  \
        throw GpuError("no vk" #name);
    PATINA_VK_INSTANCE(X)
#undef X
}

// The first of the best kind that has all it takes: a card of its own, else one in the processor; never a software one (the
// CPU's own path is faster). The extension by which its queues have a priority, if there is one.
const char* Device::chooseCard() {
    uint32_t count = 0;
    vk.EnumeratePhysicalDevices(m_instance, &count, nullptr);
    std::vector<VkPhysicalDevice> found(count);
    vk.EnumeratePhysicalDevices(m_instance, &count, found.data());
    int best = 0;
    const char* priorityExtension = nullptr;
    for (VkPhysicalDevice candidate : found) {
        VkPhysicalDeviceAccelerationStructurePropertiesKHR structures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
        VkPhysicalDeviceMaintenance3Properties limits{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES};
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &limits};
        vk.GetPhysicalDeviceProperties2(candidate, &properties);
        const VkPhysicalDeviceType type = properties.properties.deviceType;
        const int kind = type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2
                         : type == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU ? 1 : 0;
        if (kind <= best || properties.properties.apiVersion < VK_API_VERSION_1_2 ||
            properties.properties.limits.maxPushConstantsSize < kPushSize)
            continue;
        uint32_t n = 0;
        vk.EnumerateDeviceExtensionProperties(candidate, nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> extensions(n);
        vk.EnumerateDeviceExtensionProperties(candidate, nullptr, &n, extensions.data());
        const auto has = [&](const char* what) {
            return std::any_of(extensions.begin(), extensions.end(), [&](const auto& e) { return !std::strcmp(e.extensionName, what); });
        };
        const bool hasRays = has("VK_KHR_acceleration_structure") && has("VK_KHR_ray_query") && has("VK_KHR_deferred_host_operations");
        VkPhysicalDeviceRayQueryFeaturesKHR query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
        VkPhysicalDeviceAccelerationStructureFeaturesKHR structure{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, &query};
        VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, hasRays ? &structure : nullptr};
        VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
        vk.GetPhysicalDeviceFeatures2(candidate, &features);
        if (!features.features.shaderInt64 || !f12.bufferDeviceAddress || !f12.scalarBlockLayout)
            continue;
        uint32_t families = 0;
        vk.GetPhysicalDeviceQueueFamilyProperties(candidate, &families, nullptr);
        std::vector<VkQueueFamilyProperties> family(families);
        vk.GetPhysicalDeviceQueueFamilyProperties(candidate, &families, family.data());
        // (a family that only computes, beside the frame's; else any that can)
        int chosen = -1;
        for (uint32_t i = 0; i < families; ++i)
            if ((family[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && family[i].timestampValidBits &&
                (chosen < 0 || ((family[chosen].queueFlags & VK_QUEUE_GRAPHICS_BIT) && !(family[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))))
                chosen = static_cast<int>(i);
        if (chosen < 0)
            continue;
        best = kind;
        m_physical = candidate;
        m_family = static_cast<uint32_t>(chosen);
        name = properties.properties.deviceName;
        nsPerTick = properties.properties.limits.timestampPeriod;
        // (PATINA_DEVICE=gpu-bvh: as on a device that has none, to compare the two)
        const char* env = std::getenv("PATINA_DEVICE");
        rays = hasRays && query.rayQuery && structure.accelerationStructure && !(env && !std::strcmp(env, "gpu-bvh"));
        atomics64 = f12.shaderBufferInt64Atomics;
        largestBuffer = limits.maxMemoryAllocationSize;
        if (rays) {
            properties.pNext = &structures;
            vk.GetPhysicalDeviceProperties2(candidate, &properties);
            scratchAlignment = std::max(256u, structures.minAccelerationStructureScratchOffsetAlignment);
        }
        priorityExtension = has("VK_KHR_global_priority") ? "VK_KHR_global_priority" : has("VK_EXT_global_priority") ? "VK_EXT_global_priority" : nullptr;
    }
    if (!best)
        throw GpuError("no Vulkan device with what the bakes need (64-bit integers, buffer addresses)");
    return priorityExtension;
}

void Device::openCard(const char* priorityExtension) {
    // Its queue behind everything else's, where that can be asked for: the game's frame comes first.
    const float priority = 0;
    VkDeviceQueueGlobalPriorityCreateInfoKHR low{VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR};
    low.globalPriority = VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, priorityExtension ? &low : nullptr};
    queue.queueFamilyIndex = m_family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    std::vector<const char*> extensions;
    if (priorityExtension)
        extensions.push_back(priorityExtension);
    if (rays)
        extensions.insert(extensions.end(), {"VK_KHR_acceleration_structure", "VK_KHR_ray_query", "VK_KHR_deferred_host_operations"});
    VkPhysicalDeviceRayQueryFeaturesKHR query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    query.rayQuery = VK_TRUE;
    VkPhysicalDeviceAccelerationStructureFeaturesKHR structure{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, &query};
    structure.accelerationStructure = VK_TRUE;
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, rays ? &structure : nullptr};
    f12.bufferDeviceAddress = f12.scalarBlockLayout = VK_TRUE;
    f12.shaderBufferInt64Atomics = atomics64;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
    features.features.shaderInt64 = VK_TRUE;
    VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &features};
    device.queueCreateInfoCount = 1;
    device.pQueueCreateInfos = &queue;
    device.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    device.ppEnabledExtensionNames = extensions.data();
    VkResult made = vk.CreateDevice(m_physical, &device, nullptr, &handle);
    if (made != VK_SUCCESS && queue.pNext) {   // (a priority not given to us)
        queue.pNext = nullptr;
        made = vk.CreateDevice(m_physical, &device, nullptr, &handle);
    }
    check(made, "vkCreateDevice");
#define X(name)                                                                                    \
    vk.name = reinterpret_cast<PFN_vk##name>(vk.GetDeviceProcAddr(handle, "vk" #name));            \
    if (!vk.name)                                                                                  \
        throw GpuError("no vk" #name);
    PATINA_VK_DEVICE(X)
    if (rays) {
        PATINA_VK_RAYS(X)
    }
#undef X
    vk.GetDeviceQueue(handle, m_family, 0, &m_queue);
}

// The memory for each use: the device's own; what the CPU writes (the device's own too, if there is such); what it reads
// back (cached, or reading it takes longer than the bake).
void Device::chooseMemory() {
    vk.GetPhysicalDeviceMemoryProperties(m_physical, &m_memory);
    const auto pick = [&](VkMemoryPropertyFlags need, VkMemoryPropertyFlags like) {
        for (const VkMemoryPropertyFlags want : {need | like, need})
            for (uint32_t i = 0; i < m_memory.memoryTypeCount; ++i)
                if ((m_memory.memoryTypes[i].propertyFlags & want) == want)
                    return static_cast<int>(i);
        return -1;
    };
    constexpr VkMemoryPropertyFlags kLocal = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, kSeen = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                                    kCoherent = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, kCached = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    m_memoryType[0] = pick(kLocal, 0);
    m_memoryType[1] = pick(kSeen | kCoherent, kLocal);
    m_memoryType[2] = pick(kSeen | kCached, kLocal | kCoherent);
    if (m_memoryType[2] < 0)
        m_memoryType[2] = pick(kSeen | kCoherent, 0);
    if (m_memoryType[0] < 0 || m_memoryType[1] < 0 || m_memoryType[2] < 0)
        throw GpuError("no memory of a kind the bakes need");
    uploadIsLocal = m_memory.memoryTypes[m_memoryType[1]].propertyFlags & kLocal;
    readbackIsLocal = m_memory.memoryTypes[m_memoryType[2]].propertyFlags & kLocal;
    m_coherent = m_memory.memoryTypes[m_memoryType[2]].propertyFlags & kCoherent;
    const uint64_t heap = m_memory.memoryHeaps[m_memory.memoryTypes[m_memoryType[0]].heapIndex].size;
    m_budget = heap / 4;
    largestPart = heap / 3;
}

void Device::destroy() {
    bool abandoned = false;
    for (const auto& s : m_slots)   // (a second more for one that was only slow)
        abandoned = abandoned || (s->abandoned && vk.WaitForFences(handle, 1, &s->fence, VK_TRUE, 1000000000) == VK_TIMEOUT);
    if (abandoned)
        return;   // (still at work on something: nothing of it can be freed, nor waited for)
    if (handle) {
        if (vk.DeviceWaitIdle)
            vk.DeviceWaitIdle(handle);
        for (const auto& s : m_slots) {
            for (std::vector<Buffer>* blocks : {&s->device, &s->readback})
                for (Buffer& b : *blocks)
                    release(b);
            release(s->upload);
            for (const VkAccelerationStructureKHR k : s->structures)
                vk.DestroyAccelerationStructureKHR(handle, k, nullptr);
            vk.DestroyCommandPool(handle, s->pool, nullptr);
            vk.DestroyQueryPool(handle, s->queries, nullptr);
            vk.DestroyFence(handle, s->fence, nullptr);
        }
        for (const auto& [code, made] : m_pipelines)
            try {
                vk.DestroyPipeline(handle, made.get(), nullptr);
            } catch (...) {
            }
        if (m_cache)
            vk.DestroyPipelineCache(handle, m_cache, nullptr);
        if (layout)
            vk.DestroyPipelineLayout(handle, layout, nullptr);
        if (vk.DestroyDevice)
            vk.DestroyDevice(handle, nullptr);
    }
    if (m_instance && vk.DestroyInstance)
        vk.DestroyInstance(m_instance, nullptr);
    // (the loader stays open: drivers leave threads behind that a closed library would take away under them)
}

void Device::allocate(Buffer& b, uint64_t size, Memory kind) {
    size = (size + 0xfffff) & ~uint64_t(0xfffff);
    if (size > largestBuffer)
        throw GpuError(std::format("a part too big for the device ({} MB)", size >> 20));
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                 VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (rays && kind != Memory::Readback)
        info.usage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    check(vk.CreateBuffer(handle, &info, nullptr, &b.buffer), "vkCreateBuffer");
    VkMemoryRequirements need;
    vk.GetBufferMemoryRequirements(handle, b.buffer, &need);
    VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo memory{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &flags};
    memory.allocationSize = need.size;
    memory.memoryTypeIndex = static_cast<uint32_t>(m_memoryType[static_cast<int>(kind)]);
    if (!(need.memoryTypeBits >> memory.memoryTypeIndex & 1))
        throw GpuError("a buffer the memory can't hold");
    check(Meets(Failure::Memory) ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vk.AllocateMemory(handle, &memory, nullptr, &b.memory), "vkAllocateMemory");
    check(vk.BindBufferMemory(handle, b.buffer, b.memory, 0), "vkBindBufferMemory");
    if (kind != Memory::Device)
        check(vk.MapMemory(handle, b.memory, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&b.mapped)), "vkMapMemory");
    VkBufferDeviceAddressInfo address{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    address.buffer = b.buffer;
    b.address = vk.GetBufferDeviceAddress(handle, &address);
    b.size = size;
}

void Device::release(Buffer& b) {
    if (b.buffer)
        vk.DestroyBuffer(handle, b.buffer, nullptr);
    if (b.memory)
        vk.FreeMemory(handle, b.memory, nullptr);
    b = {};
}

void Device::releaseMemory(Slot& slot, const std::function<bool()>& enough) {
    const auto rest = [] {
        if (const double idle = s_idle; idle > 0)
            std::this_thread::sleep_for(std::chrono::nanoseconds(static_cast<int64_t>(idle)));
    };
    for (std::vector<Buffer>* blocks : {&slot.device, &slot.readback})
        for (; !blocks->empty() && !enough(); blocks->pop_back(), rest())
            release(blocks->back());
    if (slot.upload.size && !enough())
        release(slot.upload), rest();
}

uint64_t Device::budget() const {
    const uint64_t host = s_mostMemory;
    return std::min(host ? host : kBudget, m_budget);
}

void Device::MostMemory(uint64_t bytes) { s_mostMemory = bytes; }

double Device::LongestSubmission(bool restart) { return restart ? s_longest.exchange(0) : s_longest.load(); }

void Device::noteLength(const Slot& slot, uint32_t submission) const {
    const auto [first, last] = slot.stamps[submission];
    uint64_t from = 0, to = 0;
    if (last >= kQueries || vk.GetQueryPoolResults(handle, slot.queries, first, 1, 8, &from, 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS ||
        vk.GetQueryPoolResults(handle, slot.queries, last, 1, 8, &to, 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
        return;
    const double ns = double(to - from) * nsPerTick;
    for (double longest = s_longest; ns > longest && !s_longest.compare_exchange_weak(longest, ns);) { }
}

// The slots of bakes given up that the device is done with are free again; whether there are any it isn't done with.
bool Device::reclaim() {
    bool any = false, freed = false;
    for (const auto& s : m_slots) {
        if (!s->abandoned)
            continue;
        const VkResult result = s->left ? vk.GetFenceStatus(handle, s->fence) : VK_NOT_READY;
        if (result == VK_NOT_READY) {
            any = true;
            continue;
        }
        check(result, "vkGetFenceStatus");
        for (const VkAccelerationStructureKHR k : s->structures)
            vk.DestroyAccelerationStructureKHR(handle, k, nullptr);
        s->structures.clear();
        std::lock_guard<std::mutex> lock(m_queueMutex);
        std::erase_if(m_running, [&](const Running& r) { return r.slot == s.get(); });
        s->abandoned = s->left = s->busy = false;
        freed = true;
    }
    if (freed)
        m_slotFree.notify_all();
    return any;
}

Slot& Device::take(const Needs& needs) {
    const auto sum = [](const std::vector<uint64_t>& sizes) { return std::accumulate(sizes.begin(), sizes.end(), uint64_t(0)); };
    const auto sizesOf = [](const std::vector<Buffer>& blocks) {
        std::vector<uint64_t> out;
        for (const Buffer& b : blocks)
            out.push_back(b.size);
        return out;
    };
    struct More {
        std::vector<uint64_t> device, readback;
        uint64_t upload = 0;
    };
    // (an upload that grows is made anew: by doubling, so seldom, and it is small)
    const auto missing = [&](const Slot& s) {
        return More{Blocks::Missing(needs.device, sizesOf(s.device), kDeviceBlock), Blocks::Missing(needs.readback, sizesOf(s.readback), kReadbackBlock),
                    s.upload.size >= needs.upload && s.upload.size ? 0 : std::bit_ceil(std::max(needs.upload, kLeastUpload))};
    };
    const auto size = [&](const More& m) { return sum(m.device) + sum(m.readback) + m.upload; };
    const uint64_t need = size(missing({}));
    if (need > largestPart)
        throw GpuError(std::format("a part too big for the device ({} MB)", need >> 20));
    if (s_mostMemory && s_idle >= 0 && need > budget())
        throw GpuError(std::format("a part of {} MB, and the host allows {} at a pace", need >> 20, budget() >> 20));
    std::unique_lock<std::mutex> lock(m_slotMutex);
    const auto held = [&](bool all) {
        uint64_t bytes = 0;
        for (const auto& s : m_slots)
            if (all || s->busy)
                bytes += sum(sizesOf(s->device)) + sum(sizesOf(s->readback)) + s->upload.size;
        return bytes;
    };
    Slot* slot = nullptr;
    const auto room = [&] {
        size_t busy = 0;
        for (const auto& s : m_slots)
            busy += s->busy;
        return busy == 0 || (busy < kSlots && held(false) + need <= budget());
    };
    for (;;) {
        const bool waits = reclaim();
        if (room())
            break;
        if (!waits) {
            m_slotFree.wait(lock);
            continue;
        }
        for (const auto& s : m_slots)   // (nobody tells when the device is done with one given up)
            if (s->abandoned && std::chrono::steady_clock::now() - s->abandonedAt > kStuck)
                throw DeviceFailed("the device is stuck");
        m_slotFree.wait_for(lock, kLook);
    }
    // the idle one that lacks least; what it lacks is added
    uint64_t least = 0;
    for (const auto& s : m_slots)
        if (!s->busy)
            if (const uint64_t lacks = size(missing(*s)); !slot || lacks < least)
                slot = s.get(), least = lacks;
    if (!slot) {
        auto made = std::make_unique<Slot>();
        slot = made.get();
        try {
            VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            pool.queueFamilyIndex = m_family;
            check(vk.CreateCommandPool(handle, &pool, nullptr, &slot->pool), "vkCreateCommandPool");
            VkQueryPoolCreateInfo queries{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            queries.queryType = VK_QUERY_TYPE_TIMESTAMP;
            queries.queryCount = kQueries;
            check(vk.CreateQueryPool(handle, &queries, nullptr, &slot->queries), "vkCreateQueryPool");
            VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            check(vk.CreateFence(handle, &fence, nullptr, &slot->fence), "vkCreateFence");
        } catch (...) {
            vk.DestroyCommandPool(handle, slot->pool, nullptr);
            vk.DestroyQueryPool(handle, slot->queries, nullptr);
            vk.DestroyFence(handle, slot->fence, nullptr);
            throw;
        }
        m_slots.push_back(std::move(made));
    }
    slot->busy = true;
    try {
        More more = missing(*slot);
        const auto fits = [&] { return held(true) + size(more) <= budget(); };
        if (size(more) && !fits()) {
            for (const auto& s : m_slots)
                if (!s->busy)
                    releaseMemory(*s, fits);
            if (!fits())   // (its own blocks may be of sizes that are of no use to this part)
                releaseMemory(*slot, [] { return false; }), more = missing(*slot);
        }
        if (more.upload) {
            release(slot->upload);
            allocate(slot->upload, more.upload, Memory::Upload);
        }
        for (const auto& [blocks, sizes, kind] : {std::tuple{&slot->device, &more.device, Memory::Device}, std::tuple{&slot->readback, &more.readback, Memory::Readback}})
            for (const uint64_t bytes : *sizes) {
                Buffer made;
                try {
                    allocate(made, bytes, kind);
                } catch (...) {
                    release(made);
                    throw;
                }
                blocks->push_back(made);
            }
    } catch (...) {
        releaseMemory(*slot, [] { return false; });
        slot->busy = false;
        lock.unlock();
        m_slotFree.notify_all();
        throw;
    }
    return *slot;
}

void Device::give(Slot& slot) {
    {
        std::lock_guard<std::mutex> lock(m_slotMutex);
        slot.busy = slot.left = slot.abandoned;
    }
    m_slotFree.notify_all();
}

VkPipeline Device::pipeline(const uint32_t* code, size_t words) {
    std::promise<VkPipeline> mine;
    std::shared_future<VkPipeline> made;
    bool make = false;
    {
        std::lock_guard<std::mutex> lock(m_pipelineMutex);
        auto [at, added] = m_pipelines.try_emplace(std::vector<uint32_t>(code, code + words));
        if (added)
            at->second = mine.get_future().share();
        made = at->second;
        make = added;
    }
    if (make) {
        VkShaderModule module = VK_NULL_HANDLE;
        try {
            VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            const std::vector<uint32_t> stepwise = Uncontracted(code, words);
            info.codeSize = stepwise.size() * 4;
            info.pCode = stepwise.data();
            check(vk.CreateShaderModule(handle, &info, nullptr, &module), "vkCreateShaderModule");
            VkComputePipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            pipeline.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            pipeline.stage.module = module;
            pipeline.stage.pName = "main";
            pipeline.layout = layout;
            VkPipeline out = VK_NULL_HANDLE;
            check(vk.CreateComputePipelines(handle, m_cache, 1, &pipeline, nullptr, &out), "vkCreateComputePipelines");
            mine.set_value(out);
            // Drivers go on improving pipelines on a thread of their own, which must be gone before exit takes their
            // libraries' state away. patina_shutdown sees to that; this is for a host that didn't call it, and may
            // come too late: what a driver's compiler sets up after this is taken away before it.
            static std::once_flag said;
            std::call_once(said, [] { std::atexit(Close); });
        } catch (...) {
            mine.set_exception(std::current_exception());
        }
        if (module)
            vk.DestroyShaderModule(handle, module, nullptr);
    }
    return made.get();
}

void Device::Idle(double ns) { s_idle = ns; }

void Device::submit(Slot& slot, double seconds) {
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        slot.company = m_failed || !m_atWork.empty() || !m_running.empty();
        for (Slot* other : m_atWork)
            other->company = true;
        m_atWork.push_back(&slot);
    }
    const auto over = [&](bool failed) {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        std::erase(m_atWork, &slot);
        if (!slot.abandoned)
            std::erase_if(m_running, [&](const Running& r) { return r.slot == &slot; });
        m_failed = m_failed || failed;
        return !slot.company;
    };
    try {
        wait(slot, seconds);
    } catch (DeviceFailed& e) {
        const bool alone = over(!e.gaveUp);
        e.alone = alone || e.gaveUp;   // (its time was its own)
        throw;
    } catch (...) {
        over(false);
        throw;
    }
    over(false);
}

// How many submissions before this one the device isn't done with.
size_t Device::aheadOf(uint64_t number) {
    std::lock_guard<std::mutex> lock(m_queueMutex);
    std::erase_if(m_running, [&](const Running& r) { return r.slot->abandoned && vk.GetFenceStatus(handle, r.slot->fence) == VK_SUCCESS; });
    return std::count_if(m_running.begin(), m_running.end(), [&](const Running& r) { return r.number < number; });
}

void Device::abandon(Slot& slot) {
    const std::scoped_lock lock(m_slotMutex, m_queueMutex);
    slot.abandoned = true;
    slot.abandonedAt = std::chrono::steady_clock::now();
}

void Device::waitFor(Slot& slot, uint64_t number, double seconds) {
    using Clock = std::chrono::steady_clock;
    const size_t ahead = aheadOf(number);
    bool first = !ahead || seconds <= 0;
    Clock::time_point from = Clock::now();   // (first: when it was; else when it was submitted)
    for (;;) {
        const double gone = std::chrono::duration<double>(Clock::now() - from).count();
        const std::chrono::duration<double> now = first ? std::chrono::duration<double>(std::max(0.0, seconds - gone)) : kLook;
        const VkResult result = vk.WaitForFences(handle, 1, &slot.fence, VK_TRUE, static_cast<uint64_t>(now.count() * 1e9));
        if (result != VK_TIMEOUT && seconds > 0) {   // (0: Failure::Slow, however fast it was)
            check(result, "vkWaitForFences");
            std::lock_guard<std::mutex> lock(m_queueMutex);
            std::erase_if(m_running, [&](const Running& r) { return r.number == number; });
            return;
        }
        if (first) {
            abandon(slot);
            DeviceFailed e(std::format("a bake not done in {:.0f} s (one submission of it)", seconds));
            e.gaveUp = true;
            throw e;
        }
        if (!aheadOf(number))
            first = true, from = Clock::now();
        else if (gone > seconds * double(ahead + 1)) {   // (each of those before it has had its time)
            abandon(slot);
            throw DeviceFailed("the device is stuck");
        }
    }
}

void Device::wait(Slot& slot, double seconds) {
    if (Meets(Failure::Slow))
        seconds = 0;
    for (uint32_t k = 0; k < slot.used; ++k) {
        // At a pace: one at a time, whichever bake's it is, and the card left alone after each.
        const double idle = s_idle;
        std::unique_lock<std::mutex> turn(m_turnMutex, std::defer_lock);
        if (idle >= 0 && slot.used > 1)
            turn.lock();
        check(vk.ResetFences(handle, 1, &slot.fence), "vkResetFences");
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &slot.commands[k];
        uint64_t number;
        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            check(vk.QueueSubmit(m_queue, 1, &info, slot.fence), "vkQueueSubmit");
            number = m_submissions++;
            m_running.push_back({number, &slot});
        }
        if (Meets(Failure::Lost)) {
            vk.DeviceWaitIdle(handle);
            check(VK_ERROR_DEVICE_LOST, "vkWaitForFences");
        }
        if (Meets(Failure::LostTogether)) {
            for (int k = 0; k < 10000; ++k) {
                {
                    std::lock_guard<std::mutex> lock(m_queueMutex);
                    if (slot.company)
                        break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            vk.DeviceWaitIdle(handle);
            check(VK_ERROR_DEVICE_LOST, "vkWaitForFences");
        }
        waitFor(slot, number, seconds);
        noteLength(slot, k);
        if (turn.owns_lock() && idle > 0)
            std::this_thread::sleep_for(std::chrono::nanoseconds(static_cast<int64_t>(idle)));
    }
    if (!m_coherent) {
        std::vector<VkMappedMemoryRange> ranges;
        for (const Buffer& b : slot.readback)
            ranges.push_back({VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, b.memory, 0, VK_WHOLE_SIZE});
        check(vk.InvalidateMappedMemoryRanges(handle, static_cast<uint32_t>(ranges.size()), ranges.data()), "vkInvalidateMappedMemoryRanges");
    }
}

} // namespace patina::gpu
