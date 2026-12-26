#pragma once
// libperf (Cortex-A9 PMU) zones for the native Vita launcher, compiled only
// with OR2_VITA_LIBPERF. Once app0:libperf.suprx has opened process PMU access
// the render thread reads its own counters with user-mode MRC; before that, or
// after any failure, no instruction touches the PMU and every scope is a no-op.
// Zones are inclusive, single-threaded (the render thread) and diagnostic only:
// cycles are counted CPU work of this thread, not GPU time or wall time.
#include <cstdint>
#include <string>
namespace outrun::vita::perf {
enum Zone : unsigned {
    DeviceIndexed,DeviceUp,DeviceClear,Program,ApplyState,Textures,Constants,
    Streams,GlDraw,Target,Present,ZoneCount
};
inline constexpr unsigned Events=6;
struct Counts { std::uint32_t cycles{},ev[Events]{}; };
struct Totals { std::uint64_t cycles{},ev[Events]{},calls{}; };
extern bool enabled;
extern Totals totals[ZoneCount];
inline std::uint32_t cycles(){std::uint32_t v;__asm__ volatile("mrc p15, 0, %0, c9, c13, 0":"=r"(v));return v;}
inline void read(Counts& c){
    c.cycles=cycles();
    for(unsigned i=0;i<Events;++i){
        __asm__ volatile("mcr p15, 0, %0, c9, c12, 5"::"r"(i));
        __asm__ volatile("mrc p15, 0, %0, c9, c13, 2":"=r"(c.ev[i]));
    }
}
// Cycle-only scope for nested phases; Full also records the six events.
template<bool Full=false> struct Scope {
    Zone zone;bool on;Counts begin;
    explicit Scope(Zone z):zone(z),on(enabled){if(on){if(Full)read(begin);else begin.cycles=cycles();}}
    ~Scope(){
        if(!on)return;
        auto& t=totals[zone];++t.calls;
        if(Full){Counts end;read(end);t.cycles+=std::uint32_t(end.cycles-begin.cycles);
            for(unsigned i=0;i<Events;++i)t.ev[i]+=std::uint32_t(end.ev[i]-begin.ev[i]);}
        else t.cycles+=std::uint32_t(cycles()-begin.cycles);
    }
    Scope(const Scope&)=delete;Scope& operator=(const Scope&)=delete;
};
// Loads/starts libperf on the calling (render) thread. Every result, including
// failure, is appended to the report file; failure leaves profiling disabled.
bool start();
// Selects the same events and starts the calling thread's counters (another
// render thread); a no-op unless start() succeeded.
void start_thread();
// Called once per presented frame on the render thread.
void frame();
// Appends text to a file in the state directory from a low-priority thread, so
// that a report never stalls the thread it measures.
void log(const char* file,const std::string& text);
// One line of libperf.txt with the current frame number (any thread).
void note(const std::string& text);
// A rare operation (creating a resource, building a pipeline) that notes its
// name when it takes 3 ms or more. Not for work done for every draw.
class Slow {
public:
    explicit Slow(const char* name):name_(name),start_(now()){}
    ~Slow(){const auto us=now()-start_;if(us>=3000u)report(us);}
    Slow(const Slow&)=delete;Slow& operator=(const Slow&)=delete;
private:
    static std::uint64_t now();
    void report(std::uint64_t us)const;
    const char* name_;std::uint64_t start_;
};
void add_wall_render(std::uint64_t us);
void add_wall_audio_acq(std::uint64_t us);
void add_wall_sleep(std::uint64_t us);
void add_disp_ns(std::uint32_t pc,std::uint64_t ns);
}
#define OR2_VITA_PERF_CAT2(a,b) a##b
#define OR2_VITA_PERF_CAT(a,b) OR2_VITA_PERF_CAT2(a,b)
#ifdef OR2_VITA_LIBPERF
#define OR2_VITA_SLOW(name) const ::outrun::vita::perf::Slow OR2_VITA_PERF_CAT(or2_slow_,__LINE__)(name)
#else
#define OR2_VITA_SLOW(name) ((void)0)
#endif
#if defined(OR2_VITA_LIBPERF) && defined(OR2_VITA_LIBPERF_ZONES)
#define OR2_VITA_PERF(zone) const ::outrun::vita::perf::Scope<false> OR2_VITA_PERF_CAT(or2_perf_,__LINE__)(::outrun::vita::perf::zone)
#define OR2_VITA_PERF_FULL(zone) const ::outrun::vita::perf::Scope<true> OR2_VITA_PERF_CAT(or2_perf_,__LINE__)(::outrun::vita::perf::zone)
#else
#define OR2_VITA_PERF(zone) ((void)0)
#define OR2_VITA_PERF_FULL(zone) ((void)0)
#endif
