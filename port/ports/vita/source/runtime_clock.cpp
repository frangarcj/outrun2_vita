#include "runtime_clock.hpp"
#include <algorithm>
#include <stdexcept>
#ifdef OR2_VITA_LIBPERF
#include "perf_cycles.hpp"
#include <psp2/kernel/processmgr.h>
#endif

namespace outrun::vita {
RuntimeClock::RuntimeClock(ClockApi api):api_(api) {
    if(!api_.ticks_us || !api_.delay_us)
        throw std::invalid_argument("Vita runtime clock requires both kernel services");
}
platform::NativeRuntimePlatform RuntimeClock::binding() noexcept {
    platform::NativeRuntimePlatform p{};
    p.user=this;p.ticks=ticks;p.frequency=frequency;
    p.sleep_ns=sleep_ns;p.main_loop=main_loop;
    return p;
}
std::uint64_t RuntimeClock::ticks(void* user) {
    const auto& self=*static_cast<RuntimeClock*>(user);
    return self.api_.ticks_us(self.api_.user);
}
std::uint64_t RuntimeClock::frequency(void*) { return 1000000; }
bool RuntimeClock::main_loop(void* user) {
    return static_cast<RuntimeClock*>(user)->running();
}
void RuntimeClock::sleep_ns(void* user,std::uint64_t nanoseconds) {
    static_cast<RuntimeClock*>(user)->sleep(nanoseconds);
}
void RuntimeClock::sleep(std::uint64_t ns) {
#ifdef OR2_VITA_LIBPERF
    const std::uint64_t t0=sceKernelGetProcessTimeWide();
#endif
    // Quotient + remainder cannot overflow for UINT64_MAX, unlike ns + 999.
    std::uint64_t remaining=ns/1000+(ns%1000!=0);
    if(!remaining) remaining=1; // The upstream zero-duration retry must yield.
    while(remaining && running()) {
        // Short chunks keep an exit request responsive even for a long sleep.
        const auto chunk=static_cast<std::uint32_t>(
            std::min<std::uint64_t>(remaining,delay_quantum_us));
        const int result=api_.delay_us(api_.user,chunk);
        if(result<0) {
            int expected=0;
            error_.compare_exchange_strong(expected,result);
            request_exit();
#ifdef OR2_VITA_LIBPERF
            perf::add_wall_sleep(sceKernelGetProcessTimeWide()-t0);
#endif
            return;
        }
        remaining-=chunk;
    }
#ifdef OR2_VITA_LIBPERF
    perf::add_wall_sleep(sceKernelGetProcessTimeWide()-t0);
#endif
}
}
