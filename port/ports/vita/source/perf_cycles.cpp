#include "perf_cycles.hpp"
#include "runtime/frame_profile.hpp"
#include <libperf.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/power.h>
#include <psp2/kernel/threadmgr.h>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <cstdio>
#include <malloc.h>

namespace outrun::vita::perf {
bool enabled=false;
namespace {
// Report text waits here for the writer thread: an append on the memory card
// takes tens of milliseconds.
std::mutex log_mutex;
std::map<std::string,std::string> log_pending;
}
void log(const char* file,const std::string& text){std::lock_guard lock{log_mutex};log_pending[file]+=text;}
Totals totals[ZoneCount];
namespace {
constexpr const char* ReportFile="libperf.txt";
constexpr unsigned Window=300;
// Cortex-A9 events: renamed instructions, D-cache refill/access, I-cache
// refill, mispredicted branches, main TLB D-side refill.
constexpr SceUInt8 EventCodes[Events]{0x68,0x03,0x04,0x01,0x10,0x05};
constexpr const char* EventNames[Events]{"instr","dmiss","daccess","imiss","brmiss","dtlb"};
constexpr const char* ZoneNames[ZoneCount]{"device indexed draw","device UP draw","device clear","program lookup","apply state",
    "textures/samplers","vertex constants","streams/attributes","vitaGL draw call","bind target","present"};
// Only the thread that called start() counts for the profile clocks; other
// threads may lack PMU user access, so their scopes read a constant (zero
// durations). The thread is told apart by its TPIDRURO thread pointer: one
// instruction, where a thread_local access costs a kernel call on the Vita.
std::uint32_t thread_pointer(){std::uint32_t v;__asm__ volatile("mrc p15, 0, %0, c13, c0, 3":"=r"(v));return v;}
std::uint32_t profiled_thread=0;
std::uint64_t cycles64(){
    if(thread_pointer()!=profiled_thread)return 0;
    static std::uint32_t last_low=0;static std::uint64_t high=0; // that one thread only
    const std::uint32_t low=cycles();if(low<last_low)high+=std::uint64_t(1)<<32;
    last_low=low;return high|low;
}
Counts last{};
Totals frame_totals{};
std::uint64_t last_us=0,window_us=0,frames=0,window_frames=0;
std::uint64_t wall_render_us=0,wall_audio_acq_us=0,wall_sleep_us=0,wall_min_us=~0ull,wall_max_us=0;
std::atomic<std::uint64_t> wall_audio_mix_us{0},wall_audio_bgm_us{0},wall_audio_se_us{0},wall_audio_voices{0},wall_audio_calls{0};
std::uint64_t disp_ns[6]{}; // 0=area/sky, 1=hud/2d, 2=cars, 3=robots, 4=refl/part, 5=other/flush
std::atomic<std::uint64_t> current_frame{0};
std::uint64_t wall_missed=0;
void log_flush(){
    std::map<std::string,std::string> work;
    {std::lock_guard lock{log_mutex};work.swap(log_pending);}
    for(const auto& item:work)
        if(auto* out=std::fopen(("ux0:data/outrun2-vita/state/"+item.first).c_str(),"a")){
            std::fwrite(item.second.data(),1,item.second.size(),out);std::fclose(out);}
}
int log_thread(SceSize,void*){for(;;){sceKernelDelayThread(500*1000);log_flush();}}
void log_start(){
    const SceUID id=sceKernelCreateThread("or2 perf log",log_thread,191,64*1024,0,SCE_KERNEL_CPU_MASK_USER_1,nullptr);
    if(id>=0)sceKernelStartThread(id,0,nullptr);
}
void line(const char* text){sceClibPrintf("%s\n",text);log(ReportFile,std::string(text)+"\n");}
void report(){
    char text[256];
    const int arm=scePowerGetArmClockFrequency();
    const double mhz=arm>0?double(arm):444.0,n=double(window_frames);
    std::snprintf(text,sizeof text,"LIBPERF frames=%llu..%llu wall=%.3f ms/frame cpu=%.3f ms/frame (%.1f%% of wall) arm=%d MHz",
        (unsigned long long)(frames-window_frames+1),(unsigned long long)frames,double(window_us)/n/1000.0,
        double(frame_totals.cycles)/mhz/n/1000.0,window_us?100.0*double(frame_totals.cycles)/mhz/double(window_us):0.0,arm);
    line(text);
    const std::uint64_t amix_us=wall_audio_mix_us.exchange(0,std::memory_order_relaxed);
    const std::uint64_t abgm_us=wall_audio_bgm_us.exchange(0,std::memory_order_relaxed);
    const std::uint64_t ase_us=wall_audio_se_us.exchange(0,std::memory_order_relaxed);
    const std::uint64_t avoices=wall_audio_voices.exchange(0,std::memory_order_relaxed);
    const std::uint64_t acalls=wall_audio_calls.exchange(0,std::memory_order_relaxed);
    std::snprintf(text,sizeof text,"LIBPERF wall_split render=%.3f audio_acq=%.3f audio_mix=%.3f(bgm=%.3f se=%.3f v=%.1f c=%.2f) sleep=%.3f other=%.3f min=%.2f max=%.2f over25=%llu/%llu",
        double(wall_render_us)/n/1000.0,double(wall_audio_acq_us)/n/1000.0,double(amix_us)/n/1000.0,
        double(abgm_us)/n/1000.0,double(ase_us)/n/1000.0,acalls?double(avoices)/double(acalls):0.0,double(acalls)/n,
        double(wall_sleep_us)/n/1000.0,
        double(window_us>wall_render_us+wall_audio_acq_us+wall_sleep_us?window_us-wall_render_us-wall_audio_acq_us-wall_sleep_us:0)/n/1000.0,
        wall_min_us==~0ull?0.0:double(wall_min_us)/1000.0,double(wall_max_us)/1000.0,
        (unsigned long long)wall_missed,(unsigned long long)window_frames);
    line(text);
    wall_render_us=0;wall_audio_acq_us=0;wall_sleep_us=0;wall_min_us=~0ull;wall_max_us=0;wall_missed=0;
    for(auto& x:disp_ns)x=0;
    std::snprintf(text,sizeof text,"LIBPERF frame events/frame instr=%.0f dmiss=%.0f daccess=%.0f imiss=%.0f brmiss=%.0f dtlb=%.0f IPC=%.3f",
        frame_totals.ev[0]/n,frame_totals.ev[1]/n,frame_totals.ev[2]/n,frame_totals.ev[3]/n,frame_totals.ev[4]/n,frame_totals.ev[5]/n,
        frame_totals.cycles?double(frame_totals.ev[0])/double(frame_totals.cycles):0.0);
    line(text);
    for(unsigned z=0;z<ZoneCount;++z){
        auto& t=totals[z];if(!t.calls)continue;
        int used=std::snprintf(text,sizeof text,"LIBPERF zone %-20s %8.3f ms/frame calls/frame %7.1f cycles/call %8.0f",
            ZoneNames[z],double(t.cycles)/mhz/n/1000.0,double(t.calls)/n,double(t.cycles)/double(t.calls));
        bool events=false;for(unsigned i=0;i<Events;++i)events|=t.ev[i]!=0;
        if(events)for(unsigned i=0;i<Events&&used>0&&unsigned(used)<sizeof text;++i)
            used+=std::snprintf(text+used,sizeof text-used," %s/call %.0f",EventNames[i],double(t.ev[i])/double(t.calls));
        line(text);t=Totals{};
    }
    frame_totals=Totals{};window_us=0;window_frames=0;
    // The game's own scopes (event/display callbacks, renderer zones), in
    // render-thread CPU time over this window's race frames, then reset.
    auto& profile=runtime::frame_profile();
    if(runtime::profile_collection_enabled()&&profile.frames){
        if(auto* out=std::fopen("ux0:data/outrun2-vita/state/profile.txt","a")){ // profiling builds only
            std::fprintf(out,"LIBPERF profile (CPU cycles of the render thread at %d MHz, race frames of this window)\n",arm);
            runtime::frame_profile_report(out,profile,40);std::fclose(out);
        }
        const bool active=profile.active;const auto start=profile.last_frame_start;
        profile=runtime::FrameProfile{};profile.active=active;profile.last_frame_start=start;
        for(auto* zone:platform::pc_perf_zones()){zone->ticks=0;zone->calls=0;}
    }
}
}
bool start(){
    char text[192];
    int status=0;
    log_start();
    const SceUID module=sceKernelLoadStartModule("app0:libperf.suprx",0,nullptr,0,nullptr,&status);
    std::snprintf(text,sizeof text,"LIBPERF load module=0x%08X start_status=%d",unsigned(module),status);line(text);
    last_us=sceKernelGetProcessTimeWide(); // wall windows are reported either way
    if(module<0||status!=SCE_KERNEL_START_SUCCESS){line("LIBPERF disabled: user module did not start (launch through LPRFLOAD0 so libperf.skprx is loaded); wall time only");return false;}
    int rc=scePerfArmPmonStop(SCE_PERF_ARM_PMON_THREAD_ID_SELF);
    for(unsigned i=0;i<Events&&rc>=0;++i)rc=scePerfArmPmonSelectEvent(SCE_PERF_ARM_PMON_THREAD_ID_SELF,i,EventCodes[i]);
    if(rc>=0)rc=scePerfArmPmonReset(SCE_PERF_ARM_PMON_THREAD_ID_SELF);
    if(rc>=0)rc=scePerfArmPmonStart(SCE_PERF_ARM_PMON_THREAD_ID_SELF);
    std::snprintf(text,sizeof text,"LIBPERF configure rc=0x%08X events=0x68,0x03,0x04,0x01,0x10,0x05",unsigned(rc));line(text);
    if(rc<0)return false;
    enabled=true;read(last);last_us=sceKernelGetProcessTimeWide();
    // Profile scopes (when collection is enabled) count render-thread cycles.
    profiled_thread=thread_pointer();
    const int arm=scePowerGetArmClockFrequency();
    const std::uint64_t hz=std::uint64_t(arm>0?arm:444)*1000000u;
    runtime::profile_clock()={cycles64,hz};
    platform::pc_perf_clock()={cycles64,hz};
    return true;
}
void start_thread(){
    if(!enabled)return;
    int rc=scePerfArmPmonStop(SCE_PERF_ARM_PMON_THREAD_ID_SELF);
    for(unsigned i=0;i<Events&&rc>=0;++i)rc=scePerfArmPmonSelectEvent(SCE_PERF_ARM_PMON_THREAD_ID_SELF,i,EventCodes[i]);
    if(rc>=0)rc=scePerfArmPmonReset(SCE_PERF_ARM_PMON_THREAD_ID_SELF);
    if(rc>=0)rc=scePerfArmPmonStart(SCE_PERF_ARM_PMON_THREAD_ID_SELF);
    char text[96];std::snprintf(text,sizeof text,"LIBPERF render thread configure rc=0x%08X",unsigned(rc));line(text);
}
namespace {
void hitch(std::uint64_t dt){
    current_frame.store(frames+1,std::memory_order_relaxed);
    if(dt>25000u){ // at least one vblank missed
        ++wall_missed;
        if(frames>900){char text[96];std::snprintf(text,sizeof text,"HITCH %.2f ms",double(dt)/1000.0);note(text);}
    }
}
}
void frame(){
    if(!enabled){
        // No PMU access (an emulator, or no libperf.skprx): wall time per window only.
        const std::uint64_t us=sceKernelGetProcessTimeWide();
        const std::uint64_t dt=us-last_us;hitch(dt);if(dt>wall_max_us)wall_max_us=dt;
        window_us+=dt;last_us=us;++frames;
        if(++window_frames==Window){
            char text[200];
            std::snprintf(text,sizeof text,"LIBPERF frames=%llu..%llu wall=%.3f ms/frame render=%.3f max=%.2f over25=%llu heap_used=%u (PMU unavailable)",
                (unsigned long long)(frames-window_frames+1),(unsigned long long)frames,double(window_us)/window_frames/1000.0,
                double(wall_render_us)/window_frames/1000.0,double(wall_max_us)/1000.0,(unsigned long long)wall_missed,unsigned(mallinfo().uordblks));
            line(text);window_us=0;window_frames=0;wall_render_us=0;wall_max_us=0;wall_missed=0;
        }
        return;
    }
    Counts now;read(now);const std::uint64_t us=sceKernelGetProcessTimeWide();
    const std::uint64_t dt=us-last_us;
    if(dt<wall_min_us)wall_min_us=dt;
    if(dt>wall_max_us)wall_max_us=dt;
    hitch(dt);
    frame_totals.cycles+=std::uint32_t(now.cycles-last.cycles);
    for(unsigned i=0;i<Events;++i)frame_totals.ev[i]+=std::uint32_t(now.ev[i]-last.ev[i]);
    window_us+=dt;last=now;last_us=us;++frames;++window_frames;
    if(window_frames==Window)report();
}
void note(const std::string& text){
    char head[48];std::snprintf(head,sizeof head,"NOTE f%llu ",(unsigned long long)current_frame.load(std::memory_order_relaxed)+1);
    log(ReportFile,head+text+"\n");
}
std::uint64_t Slow::now(){return sceKernelGetProcessTimeWide();}
void Slow::report(std::uint64_t us)const{char text[96];std::snprintf(text,sizeof text,"SLOW %s %.2f ms",name_,double(us)/1000.0);note(text);}
void add_wall_render(std::uint64_t us){wall_render_us+=us;}
void add_wall_audio_acq(std::uint64_t us){wall_audio_acq_us+=us;}
void add_wall_audio_mix(std::uint64_t us){wall_audio_mix_us.fetch_add(us,std::memory_order_relaxed);}
void add_wall_audio_split(std::uint64_t bgm_us,std::uint64_t se_us,std::uint32_t voices){
    wall_audio_bgm_us.fetch_add(bgm_us,std::memory_order_relaxed);
    wall_audio_se_us.fetch_add(se_us,std::memory_order_relaxed);
    wall_audio_voices.fetch_add(voices,std::memory_order_relaxed);
    wall_audio_calls.fetch_add(1u,std::memory_order_relaxed);
}
void add_wall_sleep(std::uint64_t us){wall_sleep_us+=us;}
void add_disp_ns(std::uint32_t pc,std::uint64_t ns){
    unsigned b=5;
    switch(pc){
    case 0x44f120u:case 0x4521c0u:b=0;break;
    case 0x4beb00u:case 0x4998c0u:case 0x428170u:case 0x42d710u:b=1;break;
    case 0x49f3e0u:case 0x4ae5f0u:case 0x49f400u:case 0x4adac0u:b=2;break;
    case 0x4879b0u:case 0x4879d0u:case 0x487880u:b=3;break;
    case 0x414340u:case 0x41bd10u:b=4;break;
    default:b=5;break;
    }
    disp_ns[b]+=ns;
}
}
