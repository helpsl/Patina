#pragma once

// Threads where there are any. In WebAssembly without them (a page can have them only if its server sends the headers that
// allow shared memory) all is done by the one that calls, and a lock is nothing.

#if defined(__wasi__) && !defined(_REENTRANT)

namespace patina::detail {

inline constexpr bool kThreads = false;
struct Mutex {
    void lock() {}
    void unlock() {}
};
struct ThreadId {
    friend bool operator==(ThreadId, ThreadId) { return true; }
};
inline ThreadId ThisThread() { return {}; }

} // namespace patina::detail

#else

#include <mutex>
#include <thread>

namespace patina::detail {

inline constexpr bool kThreads = true;
using Mutex = std::mutex;
using ThreadId = std::thread::id;
inline ThreadId ThisThread() { return std::this_thread::get_id(); }

} // namespace patina::detail

#endif

namespace patina::detail {

struct Locked {
    explicit Locked(Mutex& m) : mutex(m) { mutex.lock(); }
    ~Locked() { mutex.unlock(); }
    Locked(const Locked&) = delete;
    Locked& operator=(const Locked&) = delete;
    Mutex& mutex;
};

} // namespace patina::detail
