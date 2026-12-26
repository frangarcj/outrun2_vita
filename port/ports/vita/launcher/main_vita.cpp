#include "game_launch.hpp"
#include "frame_sink_vita.hpp"
#include "audio_output.hpp"
#include "input.hpp"
#include "startup_message.hpp"
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/threadmgr.h>
#include <cstdio>
#include <exception>
#include <memory>
#include <malloc.h>
#ifdef OR2_VITA_GPU
#include "vitagl_device.hpp"
#include "threaded_device.hpp"
#endif
#ifdef OR2_VITA_LIBPERF
#include "perf_cycles.hpp"
#include "platform/retail_asset_store.hpp"
#endif
#ifdef OR2_VITA_MAX_CLOCKS
#include <psp2/power.h>
#endif

// The reference renderer cannot allocate frontend textures within VitaSDK's
// default 128 MiB heap. On the console (2026-11-24) the race route uses up to
// 161.7 MB of heap by frame 2400 and 118 MB of user memory stay free after the
// GPU pools are made: 160 MiB left 6 MB of margin and measurement builds ran
// out of it. Not a measured full-game requirement.
extern "C" {
#ifdef OR2_VITA_GPU
unsigned int _newlib_heap_size_user = 192u * 1024u * 1024u;
#else
unsigned int _newlib_heap_size_user = 256u * 1024u * 1024u;
#endif
}

#ifdef OR2_VITA_RELEASE
extern "C" std::uint32_t vgl_refused_transfers[4]; // patches/vitagl/0009
#endif
namespace {
[[noreturn]] void fatal_exit(int code) {
    sceKernelExitProcess(code);
    // Vita3K schedules process exit on its UI thread; do not execute the next
    // function if its exit import temporarily returns before teardown.
    for(;;)sceKernelDelayThread(1000);
}
}
// Keep a fatal libc/assert failure visible when stderr is unavailable on Vita.
extern "C" [[noreturn]] void __wrap_abort() {
    sceClibPrintf("OR2 FATAL abort: caller=%p\n",__builtin_return_address(0));
    fatal_exit(20);
}
extern "C" [[noreturn]] void __wrap___assert_func(const char* file,int line,const char* function,const char* expression) {
    sceClibPrintf("OR2 FATAL assertion: %s:%d %s: %s\n",file,line,function?function:"",expression);
    fatal_exit(21);
}
extern "C" [[noreturn]] void __wrap__ZSt21__glibcxx_assert_failPKciS0_S0_(const char* file,int line,const char* function,const char* expression) {
    __wrap___assert_func(file,line,function,expression);
}

int main() {
    namespace ov = outrun::vita;
    // A worker/noexcept failure must be readable in emulator/device logs;
    // newlib's default abort becomes an undefined ARM instruction.
    std::set_terminate([] {
        const char* message="no active C++ exception";
        try { if(auto error=std::current_exception())std::rethrow_exception(error); }
        catch(const std::exception& error) {
            sceClibPrintf("OR2 FATAL terminate: %s\n",error.what());
            if(auto* out=std::fopen("ux0:data/outrun2-vita/state/fatal.txt","w")) {
                std::fprintf(out,"C++ terminate: %s\n",error.what());std::fclose(out);
            }
            ov::restart_with_error(std::string("  The game stopped with an error:\n\n  ")+error.what()+"\n\n  Please report it and attach this file:\n  ux0:data/outrun2-vita/state/launcher.txt\n");
            fatal_exit(19);
        } catch(...) { message="non-standard C++ exception"; }
        sceClibPrintf("OR2 FATAL terminate: %s\n",message);
        fatal_exit(19);
    });
    sceIoMkdir("ux0:data/outrun2-vita",0777);
    sceIoMkdir("ux0:data/outrun2-vita/state",0777);
    // After an error the first run's log stays as it was, to be sent with a report.
    if(const auto error=ov::take_pending_error();!error.empty()){ov::show_message(error);sceKernelExitProcess(1);}
    if(const auto missing=ov::missing_requirement();!missing.empty()){ov::show_message(missing);sceKernelExitProcess(2);}
    std::FILE* log = std::fopen("ux0:data/outrun2-vita/state/launcher.txt","w");
    const auto status = [log](const std::string& text) {
        sceClibPrintf("%s\n",text.c_str());
        if (log) {
            const auto heap = mallinfo();
            std::fprintf(log,"[%.2f s] %s\nHeap used=%u free=%u arena=%u bytes\n",
                double(sceKernelGetProcessTimeWide())/1e6,text.c_str(),unsigned(heap.uordblks),unsigned(heap.fordblks),unsigned(heap.arena));
            SceKernelFreeMemorySizeInfo memory{};memory.size=sizeof(memory);
            const int memory_rc=sceKernelGetFreeMemorySize(&memory);
            if(memory_rc>=0)std::fprintf(log,"Memory free rc=%d user=%u cdram=%u phycont=%u bytes\n",memory_rc,unsigned(memory.size_user),unsigned(memory.size_cdram),unsigned(memory.size_phycont));
            else std::fprintf(log,"Memory free unavailable rc=%d\n",memory_rc);
            std::fflush(log);
        }
    };
#ifdef OR2_VITA_MAX_CLOCKS
    // Explicit maximum clocks, each request checked; readback is the API's
    // view and a clock plugin may still override it.
    {
        const int arm=scePowerSetArmClockFrequency(444),bus=scePowerSetBusClockFrequency(222);
        const int gpu=scePowerSetGpuClockFrequency(222),xbar=scePowerSetGpuXbarClockFrequency(166);
        status("Clocks requested arm=444 bus=222 gpu=222 xbar=166 rc="+std::to_string(arm)+"/"+std::to_string(bus)+"/"+std::to_string(gpu)+"/"+std::to_string(xbar)+
            " observed="+std::to_string(scePowerGetArmClockFrequency())+"/"+std::to_string(scePowerGetBusClockFrequency())+"/"+
            std::to_string(scePowerGetGpuClockFrequency())+"/"+std::to_string(scePowerGetGpuXbarClockFrequency()));
    }
#endif
#ifdef OR2_VITA_LIBPERF
    status(std::string("libperf PMU zones: ")+(ov::perf::start()?"counting on the render thread":"disabled, see libperf.txt"));
#endif
#ifdef OR2_VITA_LIBPERF
    outrun::platform::retail_asset_trace=[](const char* what,const char* name,std::size_t bytes,double ms){
        char text[256];std::snprintf(text,sizeof text,"%s %s %u bytes %.2f ms",what,name,unsigned(bytes),ms);ov::perf::note(text);
    };
#endif
    ov::LaunchResult result;
    try {
#ifdef OR2_VITA_GPU
        status("OutRun 2006 for PS Vita " OR2_VITA_VERSION);
#ifdef OR2_VITA_GPU_INDEXED
        status("Indexed vertex execution: GPU");
#else
        status("Indexed vertex execution: CPU reference");
#endif
#ifdef OR2_VITA_GPU_UP
        status("Immediate vertex execution: GPU");
#else
        status("Immediate vertex execution: CPU reference");
#endif
#else
        status("Experimental r4dius/GameHost launcher; reference CPU renderer, not a release build");
#endif
        ov::RuntimeClock clock(ov::vita_clock_api());
#ifdef OR2_VITA_GPU
        ov::VitaGpuFrameSink sink;
#else
        ov::VitaFrameSink sink;
#endif
        auto audio = std::make_unique<ov::QueuedAudioOutput>(ov::native_audio_device());
        ov::PadMapper mapper;
        int input_error = ov::initialize_controller();
        if (input_error < 0) result = {7,"controller-init",std::to_string(input_error),0};
        else {
            const auto read_pad = [&] {
                outrun::runtime::PadSnapshot pad;
                const int rc = ov::read_controller(mapper,pad);
                if (rc < 0) { input_error = rc; clock.request_exit(); }
                return pad;
            };
            ov::LaunchOptions options{"ux0:data/outrun2-vita/game","ux0:data/outrun2-vita/state",0};
            options.collect_profiles = OR2_VITA_PROFILE != 0;
#ifdef OR2_VITA_GPU
#ifdef OR2_VITA_RENDER_THREAD
            options.device_factory=ov::make_threaded_vitagl_device;
#else
            options.device_factory=ov::make_vitagl_device;
#endif
#endif
            result = ov::launch_game(options,clock,sink,*audio,read_pad,status);
            if (input_error < 0) result = {7,"controller-read",std::to_string(input_error),result.frames};
        }
    } catch (const std::exception& e) { result = {19,"native-exception",e.what(),0}; }
#ifdef OR2_VITA_GPU
    std::string gpu_exit_error;
    if(!ov::finish_render_thread(gpu_exit_error)) {
        if(!result.code) result={9,"gpu-shutdown",gpu_exit_error,result.frames};
        else result.detail+="; GPU shutdown: "+gpu_exit_error;
    }
#endif
#ifdef OR2_VITA_RELEASE
    if(vgl_refused_transfers[0]) {
        char text[128];
        std::snprintf(text,sizeof text,"Texture transfers refused by the GPU and copied by the CPU: %u, last 0x%08X from 0x%08X to 0x%08X",
            unsigned(vgl_refused_transfers[0]),unsigned(vgl_refused_transfers[1]),unsigned(vgl_refused_transfers[2]),unsigned(vgl_refused_transfers[3]));
        status(text);
    }
#endif
    status("Exit code="+std::to_string(result.code)+" phase="+result.phase+" frames="+std::to_string(result.frames));
    status(result.detail);
    if (log) std::fclose(log);
    if (result.code) ov::restart_with_error("  The game stopped with an error:\n\n  "+result.phase+": "+result.detail+
        "\n\n  Please report it and attach this file:\n  ux0:data/outrun2-vita/state/launcher.txt\n");
    sceKernelExitProcess(result.code);
    return result.code;
}
