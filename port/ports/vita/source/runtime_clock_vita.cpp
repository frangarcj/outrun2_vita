#include "runtime_clock.hpp"
#include <psp2/kernel/threadmgr.h>

namespace outrun::vita {
namespace {
std::uint64_t ticks_us(void*) { return sceKernelGetSystemTimeWide(); }
int delay_us(void*,std::uint32_t value) { return sceKernelDelayThread(value); }
}
ClockApi vita_clock_api() noexcept { return {nullptr,ticks_us,delay_us}; }
}
