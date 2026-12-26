#include "runtime_clock.hpp"
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
unsigned checks=0;
void check(bool ok,const char* why) {
    ++checks;
    if(!ok) throw std::runtime_error(why);
}
struct Kernel {
    std::uint64_t now=0x100000000ull;
    std::vector<std::uint32_t> sleeps;
    int error=0;
    outrun::vita::RuntimeClock* stop_on_delay=nullptr;
};
std::uint64_t ticks(void* user) { return static_cast<Kernel*>(user)->now; }
int delay(void* user,std::uint32_t us) {
    auto& k=*static_cast<Kernel*>(user);
    k.sleeps.push_back(us);
    if(k.stop_on_delay) k.stop_on_delay->request_exit();
    if(k.error<0) return k.error;
    k.now+=us;
    return 0;
}
outrun::vita::ClockApi api(Kernel& k) { return {&k,ticks,delay}; }
}
int main() {
    using namespace outrun::platform;
    using outrun::vita::RuntimeClock;
    try {
        for(const bool missing_ticks:{false,true}) {
            Kernel k;auto a=api(k);
            if(missing_ticks) a.ticks_us=nullptr;else a.delay_us=nullptr;
            bool rejected=false;
            try { RuntimeClock invalid(a); } catch(const std::invalid_argument&) { rejected=true; }
            check(rejected,"missing kernel API was accepted");
        }
        Kernel k;RuntimeClock clock(api(k));auto p=clock.binding();
        check(runtime_platform_ready(p),"upstream did not accept the binding");
        check(p.ticks(p.user)==0x100000000ull,"clock truncated to 32 bits");
        check(p.frequency(p.user)==1000000,"clock frequency is not in microseconds");
        check(runtime_platform_clock_query(p,0x596104)==1000000,"PC frequency bridge");
        check(runtime_platform_clock_query(p,0x5960fc)==0x100000000ll,"PC counter bridge");
        const std::uint64_t ns[]{0,1,999,1000,1001,9999999,10000000,10000001,25000000};
        for(const auto n:ns) {
            k.sleeps.clear();const auto before=k.now;
            p.sleep_ns(p.user,n);
            const auto expected=n?n/1000+(n%1000!=0):1;
            check(k.now-before==expected,"nanosecond rounding");
            for(const auto chunk:k.sleeps)
                check(chunk>0 && chunk<=RuntimeClock::delay_quantum_us,"unbounded kernel delay");
        }
        k.sleeps.clear();runtime_platform_begin_frame(p);
        const auto before=k.now;
        runtime_platform_wait_pc_guard(p);
        check(k.now-before==17,"original PC guard must wait 17 us, not 17 ms");
        check(k.sleeps==std::vector<std::uint32_t>{17},"unexpected PC guard retry");
        runtime_platform_begin_frame(p);k.now+=500;
        check(runtime_platform_elapsed_ms(p)==0.5f,"elapsed milliseconds");
        k.sleeps.clear();runtime_platform_wait_pc_guard(p);
        check(k.sleeps.empty(),"already elapsed guard slept again");
        check(runtime_platform_poll(p),"clock stopped before exit request");
        clock.request_exit();
        check(!runtime_platform_poll(p),"exit request ignored");
        p.sleep_ns(p.user,1000000);
        check(k.sleeps.empty(),"sleep continued after exit");
        check(clock.last_error()==0,"normal exit invented an error");

        Kernel bad;bad.error=-37;RuntimeClock failing(api(bad));auto f=failing.binding();
        f.sleep_ns(f.user,std::numeric_limits<std::uint64_t>::max());
        check(bad.sleeps==std::vector<std::uint32_t>{10000},"huge duration overflow or ignored failure");
        check(failing.last_error()==-37 && !runtime_platform_poll(f),"kernel error was hidden");
        f.sleep_ns(f.user,1);
        check(bad.sleeps.size()==1 && failing.last_error()==-37,"failure was not sticky");

        Kernel stop;RuntimeClock cancel(api(stop));stop.stop_on_delay=&cancel;auto c=cancel.binding();
        c.sleep_ns(c.user,50000000);
        check(stop.sleeps==std::vector<std::uint32_t>{10000},"exit did not cancel remaining chunks");
        check(!runtime_platform_poll(c),"cancelled clock still polling");
        std::printf("Vita runtime clock: PASS; %u checks (fake kernel, real upstream timing)\n",checks);
        return 0;
    } catch(const std::exception& e) {
        std::fprintf(stderr,"Vita runtime clock: FAIL: %s\n",e.what());return 1;
    }
}
