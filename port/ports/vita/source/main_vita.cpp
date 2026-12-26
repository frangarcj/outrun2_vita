// Hardware bring-up of r4dius components. This is NOT the game host/renderer.
#include "input.hpp"
#include "port_checks.hpp"
#include "runtime_clock.hpp"
#include "audio_output.hpp"
#include <psp2/display.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <cstdio>
#include <exception>
#include <algorithm>
#include <cmath>

int or2_upstream_control_test();

namespace {
constexpr unsigned width=960, height=544;
void rectangle(std::uint32_t* pixels,unsigned x,unsigned y,unsigned w,unsigned h,std::uint32_t color) {
    for(unsigned row=y;row<y+h && row<height;++row)
        for(unsigned col=x;col<x+w && col<width;++col) pixels[row*width+col]=color;
}
}
int main() {
    outrun::vita::RuntimeClock clock(outrun::vita::vita_clock_api());
    auto runtime_platform=clock.binding();
    sceIoMkdir("ux0:data/outrun2-vita",0777);
    std::FILE* log=std::fopen("ux0:data/outrun2-vita/r4dius-bringup.txt","w");
    int failures=log?0:1;
    if(log) std::fprintf(log,"r4dius e1e1c592 / Vita source-port bring-up\nDiagnostics only; no game renderer or assets.\n");
    const auto start_tick=runtime_platform.ticks(runtime_platform.user);
    runtime_platform.sleep_ns(runtime_platform.user,1000000);
    const auto elapsed=runtime_platform.ticks(runtime_platform.user)-start_tick;
    if(clock.last_error()<0 || elapsed<1000) ++failures;
    if(log) std::fprintf(log,"Vita kernel clock: elapsed_us=%llu, error=%d\n",
        static_cast<unsigned long long>(elapsed),clock.last_error());
    try {
        failures+=static_cast<int>(outrun::vita::run_port_checks(log).failures);
        const int control=or2_upstream_control_test();
        failures+=control!=0;
        if(log) std::fprintf(log,"Unchanged upstream control regression: status=%d\n",control);
    } catch(const std::exception& error) {
        ++failures;
        if(log) std::fprintf(log,"FAIL exception: %s\n",error.what());
    }
    const int controller=outrun::vita::initialize_controller();
    if(controller<0) {
        ++failures;
        if(log) std::fprintf(log,"FAIL controller initialization: %d\n",controller);
    }
    if(log) {
        std::fprintf(log,"Initial failures=%d; SELECT+START exits.\n",failures);
        std::fflush(log);
    }
    const SceUID block=sceKernelAllocMemBlock("or2-r4dius-diagnostic",
        SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,0x200000,nullptr);
    void* address=nullptr;
    if(block<0 || sceKernelGetMemBlockBase(block,&address)<0) {
        if(log) {std::fprintf(log,"FAIL display allocation\n");std::fclose(log);}
        sceKernelExitProcess(2);return 2;
    }
    auto* pixels=static_cast<std::uint32_t*>(address);
    rectangle(pixels,0,0,width,height,0xFF181818u);
    rectangle(pixels,80,80,800,64,failures?0xFF3030D0u:0xFF50B040u);
    SceDisplayFrameBuf frame{};
    frame.size=sizeof(frame);frame.base=address;frame.pitch=width;
    frame.pixelformat=SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    frame.width=width;frame.height=height;
    if(sceDisplaySetFrameBuf(&frame,SCE_DISPLAY_SETBUF_NEXTFRAME)<0) {
        if(log) {std::fprintf(log,"FAIL display setup\n");std::fclose(log);}
        sceKernelExitProcess(3);return 3;
    }
    outrun::vita::QueuedAudioOutput audio(outrun::vita::native_audio_device());
    std::string audio_error;
    const bool audio_open=audio.open(audio_error);
    if(!audio_open)++failures;
    if(log) {
        std::fprintf(log,"Audio open=%d; %s; SQUARE plays a quiet synthetic tone.\n",
            audio_open,audio_error.c_str());
        std::fflush(log);
    }
    rectangle(pixels,80,80,800,64,failures?0xFF3030D0u:0xFF50B040u);
    constexpr std::size_t tone_frames=5120;
    std::vector<std::int16_t> tone(tone_frames*2);
    for(std::size_t i=0;i<tone_frames;++i) {
        const double envelope=std::min({1.0,i/480.0,(tone_frames-1-i)/480.0});
        const auto sample=static_cast<std::int16_t>(1024.0*envelope*
            std::sin(6.283185307179586*440.0*i/48000.0));
        tone[i*2]=tone[i*2+1]=sample;
    }
    outrun::vita::PadMapper mapper;
    while(controller>=0 && outrun::platform::runtime_platform_poll(runtime_platform)) {
        outrun::runtime::PadSnapshot pad{};
        const int result=outrun::vita::read_controller(mapper,pad);
        if(result<0) {
            ++failures;
            if(log) std::fprintf(log,"FAIL controller read: %d\n",result);
            break;
        }
        if(log && (pad.down || pad.up)) {
            std::fprintf(log,"held=%llx down=%llx up=%llx left=%ld,%ld right=%ld,%ld\n",
                static_cast<unsigned long long>(pad.held),static_cast<unsigned long long>(pad.down),
                static_cast<unsigned long long>(pad.up),static_cast<long>(pad.left.x),
                static_cast<long>(pad.left.y),static_cast<long>(pad.right.x),static_cast<long>(pad.right.y));
            std::fflush(log);
        }
        constexpr auto exit_mask=outrun::runtime::PadMinus|outrun::runtime::PadPlus;
        if((pad.held&exit_mask)==exit_mask) {clock.request_exit();break;}
        if(audio_open && (pad.down&outrun::runtime::PadX) && audio.queued_frames()==0) {
            if(!audio.submit(tone,audio_error)) {
                ++failures;
                if(log)std::fprintf(log,"FAIL audio submit: %s\n",audio_error.c_str());
                break;
            }
        }
        if(audio_open && audio.last_error()) {
            ++failures;
            if(log)std::fprintf(log,"FAIL audio worker: %d\n",audio.last_error());
            break;
        }
        for(unsigned bit=0;bit<16;++bit)
            rectangle(pixels,80+bit*50,240,40,40,(pad.held&(1ull<<bit))?0xFFFFFFFFu:0xFF404040u);
        const std::int32_t axes[]{pad.left.x,pad.left.y,pad.right.x,pad.right.y};
        for(unsigned i=0;i<4;++i) {
            rectangle(pixels,80,320+i*32,800,16,0xFF404040u);
            const auto offset=static_cast<unsigned>((std::int64_t(axes[i])+32768)*792/65535);
            rectangle(pixels,80+offset,320+i*32,8,16,0xFFFFFFFFu);
        }
        if(sceDisplayWaitVblankStart()<0) {++failures;break;}
    }
    audio.close();
    if(audio_open && audio.last_error())++failures;
    if(log) {
        std::fprintf(log,"Audio accepted_frames=%llu; last_error=%d\n",
            static_cast<unsigned long long>(audio.submitted_frames()),audio.last_error());
        std::fprintf(log,"Exit failures=%d\n",failures);std::fclose(log);
    }
    // The OS releases the framebuffer after exit; it must remain live while scanned out.
    sceKernelExitProcess(failures?1:0);
    return failures?1:0;
}
