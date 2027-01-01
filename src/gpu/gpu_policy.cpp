#include "gpu.hpp"

#include "device.hpp"
#include "gpu_bake.hpp"
#include "recording.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <map>
#include <mutex>

// When a part goes to the device, and what is done when that fails.
namespace patina::gpu {

namespace {

std::atomic<bool> s_use{true};       // (UseDevice)
std::atomic<uint64_t> s_done{0};     // (BakesDone)

// Bakes go beside each other; one that was at work when the device failed goes again with no other beside it, which
// tells whose doing it was.
class Turns {
public:
    void enter(bool alone) {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_waitingAlone += alone;
        m_changed.wait(lock, [&] { return !m_alone && (alone ? m_atWork == 0 : m_waitingAlone == 0); });
        m_waitingAlone -= alone;
        m_alone = alone;
        ++m_atWork;
    }
    void leave() {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_alone = false;
            --m_atWork;
        }
        m_changed.notify_all();
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_changed;
    int m_atWork = 0, m_waitingAlone = 0;
    bool m_alone = false;   // the one at work is to have no other beside it
};
Turns s_turns;

struct Turn {
    explicit Turn(bool alone) { s_turns.enter(alone); }
    ~Turn() { s_turns.leave(); }
    Turn(const Turn&) = delete;
};

// The parts that failed the device by themselves. Other programs at work on the card may have been the reason, so each has
// another try once the device has done some more bakes, more of them each time; after the last it is the CPU's for good.
class FailureHistory {
public:
    // Why the part isn't to be tried now (nothing: it is).
    std::optional<std::string> barred(const std::string& key) {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto at = m_parts.find(key);
        if (at == m_parts.end() || (at->second.count < kMostFailures && s_done >= at->second.retryAt))
            return std::nullopt;
        return at->second.why;
    }
    // Whether it was the last try.
    bool add(const std::string& key, const std::string& why) {
        std::lock_guard<std::mutex> lock(m_mutex);
        Failures& f = m_parts[key];
        f.why = why;
        f.retryAt = s_done + (kBakesBeforeRetry << f.count);
        return ++f.count >= kMostFailures;
    }
    void forget(const std::string& key) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_parts.erase(key);
    }
    void forgetAll() {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_parts.clear();
    }

private:
    static constexpr int kMostFailures = 3;
    static constexpr uint64_t kBakesBeforeRetry = 16;   // after the first failure; twice as many after the next
    struct Failures {
        int count = 0;
        uint64_t retryAt = 0;   // the bakes done by then (BakesDone)
        std::string why;
    };
    std::mutex m_mutex;
    std::map<std::string, Failures> m_parts;
};
FailureHistory s_failures;

// Tells a part from others well enough for its failures.
std::string FailureKeyOf(const PartInput& in) {
    return std::format("{} {} {} {}", in.name ? in.name : "", in.mesh.indices.size(), in.atlas.width, in.atlas.height);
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
    const std::string key = FailureKeyOf(in);
    if (const std::optional<std::string> failure = s_failures.barred(key)) {
        why = "this part failed the device before: " + *failure;
        if (only)
            throw GpuError(why);
        return std::nullopt;
    }
    for (const bool alone : {false, true}) {
        const Turn turn(alone);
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
            Textures t = BakeOn(device, in);
            t.backend = "vulkan";
            Device::Worked();
            ++s_done;
            s_failures.forget(key);
            return t;
        } catch (const DeviceFailed& e) {
            Device::Failed(device, e.gaveUp);
            if (!alone && !e.alone) {
                std::fprintf(stderr, "patina: %s: %s with other bakes at work: again alone\n", name, e.what());
                continue;
            }
            why = e.what();
            const bool last = s_failures.add(key, why);
            if (only)
                throw;
            std::fprintf(stderr, "patina: %s baked on the CPU, now and %s: %s%s\n", name, last ? "later" : "for a while", e.what(), e.gaveUp ? "" : " with no other bake at work");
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
std::string DeviceName(std::string& why) {
    try {
        return Device::Open()->name;
    } catch (const GpuError& e) {
        why = e.what();
        return {};
    }
}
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
    s_pace.submissionNs = submission > 0 ? submission : 0;
    Device::Idle(submission > 0 ? std::max(0.0, idle) : -1);
}

void SetMostMemory(uint64_t bytes) { Device::MostMemory(bytes); }
double LongestSubmission(bool restart) { return Device::LongestSubmission(restart); }

void DispatchGroups(uint32_t groups) { s_pace.fixedGroups = groups; }
void WaveStarts(double ns) { s_pace.addedStartNs = ns; }
double LastBake() { return s_pace.lastNs; }

void FailNext(Failure what, bool forget) {
    if (forget)
        s_failures.forgetAll();
    Device::FailNext(what, forget);
}

} // namespace patina::gpu
