#pragma once
#include "platform/runtime_platform.hpp"
#include <atomic>
#include <cstdint>

namespace outrun::vita {
struct ClockApi {
    void* user{};
    std::uint64_t (*ticks_us)(void*){};
    int (*delay_us)(void*,std::uint32_t){};
};

// Keep this object and the API user alive while the runtime uses binding().
// A clock is not movable: the upstream callbacks retain its address.
class RuntimeClock {
public:
    explicit RuntimeClock(ClockApi api);
    RuntimeClock(const RuntimeClock&)=delete;
    RuntimeClock& operator=(const RuntimeClock&)=delete;
    platform::NativeRuntimePlatform binding() noexcept;
    void request_exit() noexcept { exit_.store(true); }
    bool running() const noexcept { return !exit_.load(); }
    int last_error() const noexcept { return error_.load(); }
    static constexpr std::uint32_t delay_quantum_us=10000;
private:
    ClockApi api_;
    std::atomic<bool> exit_{false};
    std::atomic<int> error_{0};
    void sleep(std::uint64_t nanoseconds);
    static std::uint64_t ticks(void* user);
    static std::uint64_t frequency(void*);
    static void sleep_ns(void* user,std::uint64_t nanoseconds);
    static bool main_loop(void* user);
};

// Implemented only in the Vita target; no host chrono fallback is used there.
ClockApi vita_clock_api() noexcept;
}
