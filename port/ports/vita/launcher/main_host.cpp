#include "game_launch.hpp"
#include "audio_output.hpp"
#include "threaded_device.hpp"
#include "system/dev_hooks.hpp"
#include "platform/retail_asset_store.hpp"
#include <cstdlib>
#include <chrono>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
namespace ov=outrun::vita;
// Capture the reference renderer and the real queued output, without claiming
// a window, speakers or any console hardware. All output stays in state_root.
class CaptureSink final : public ov::FrameSink {
public:
    // OR2_HOST_FRAME_HASHES=FILE: one FNV-1a of the RGB bytes per presented
    // frame, to compare whole runs frame by frame.
    explicit CaptureSink(std::string path):path_(std::move(path)){
        if(const char* hashes=std::getenv("OR2_HOST_FRAME_HASHES"))hashes_=std::fopen(hashes,"w");
        // OR2_HOST_SAVE=FIRST,LAST,STEP: also keeps those frames, as frame-N.ppm.
        if(const char* range=std::getenv("OR2_HOST_SAVE"))
            if(std::sscanf(range,"%u,%u,%u",&save_first_,&save_last_,&save_step_)!=3||!save_step_)throw std::invalid_argument("OR2_HOST_SAVE");
    }
    ~CaptureSink()override{if(hashes_)std::fclose(hashes_);}
    bool present(const ov::RgbaFrame& frame,std::string& error) override {
        if(!ov::valid_frame(frame)){error="Invalid capture frame";return false;}
        ++frames_;
        if(hashes_){
            std::uint32_t hash=2166136261u;
            for(std::uint32_t y=0;y<frame.height;++y){
                const auto* row=frame.data+std::size_t(y)*frame.pitch;
                for(std::uint32_t x=0;x<frame.width*4u;++x)if((x&3u)!=3u)hash=(hash^row[x])*16777619u;
            }
            std::fprintf(hashes_,"%u %08x\n",frames_,hash);
        }
        const bool keep=save_step_&&frames_>=save_first_&&frames_<=save_last_&&(frames_-save_first_)%save_step_==0;
        auto* file=std::fopen(keep?(path_.substr(0,path_.rfind('/')+1)+"frame-"+std::to_string(frames_)+".ppm").c_str():path_.c_str(),"wb");
        if(!file){error="Cannot open frame capture";return false;}
        bool ok=std::fprintf(file,"P6\n%u %u\n255\n",frame.width,frame.height)>0;
        std::vector<std::uint8_t> row(std::size_t(frame.width)*3u);
        for(std::uint32_t y=0;y<frame.height&&ok;++y) {
            for(std::uint32_t x=0;x<frame.width;++x) {
                const auto* pixel=frame.data+std::size_t(y)*frame.pitch+x*4u;
                for(unsigned channel=0;channel<3;++channel) row[x*3u+channel]=pixel[channel];
            }
            ok=std::fwrite(row.data(),1,row.size(),file)==row.size();
        }
        if(std::fclose(file)!=0)ok=false;
        if(!ok)error="Frame capture write failed";
        return ok;
    }
    unsigned frames()const{return frames_;}
private:
    std::string path_;
    std::FILE* hashes_{};
    unsigned frames_{},save_first_{},save_last_{},save_step_{};
};
struct AudioCapture {
    std::string path;
    std::FILE* file{};
    unsigned frames{};
    ~AudioCapture(){if(file)std::fclose(file);}
    ov::AudioDevice device(){
        return {this,[](void* u,unsigned frames,unsigned rate){
            auto& s=*static_cast<AudioCapture*>(u);
            if(s.file||rate!=48000)return -1;
            s.frames=frames;s.file=std::fopen(s.path.c_str(),"wb");
            return s.file?1:-1;
        },[](void* u,int,const std::int16_t* pcm){
            auto& s=*static_cast<AudioCapture*>(u);
            if(!s.file||std::fwrite(pcm,sizeof(*pcm),s.frames*2u,s.file)!=s.frames*2u)return -1;
            std::this_thread::sleep_for(std::chrono::microseconds(std::uint64_t(s.frames)*1000000u/48000u));
            return 0;
        },[](void* u,int){
            auto& s=*static_cast<AudioCapture*>(u);
            const int rc=s.file?std::fclose(s.file):0;s.file=nullptr;return rc;
        }};
    }
};
ov::ClockApi host_clock(){
    return {nullptr,[](void*)->std::uint64_t{
        return std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    },[](void*,std::uint32_t us){std::this_thread::sleep_for(std::chrono::microseconds(us));return 0;}};
}
void print_result(const ov::LaunchResult& result){
    std::printf("phase=%s code=%d frames=%llu\n%s\n",result.phase.c_str(),result.code,
                static_cast<unsigned long long>(result.frames),result.detail.c_str());
}
}

int main(int argc, char** argv) {
    const auto status=[](const std::string& text){std::printf("%s\n",text.c_str());std::fflush(stdout);};
    try {
        if(argc==3&&std::string(argv[1])=="--preflight"){
            const auto result=ov::preflight_game(argv[2],status);
            print_result(result);return result.code;
        }
        if(argc==5&&std::string(argv[1])=="--run"){
            std::size_t end=0;
            const std::string count=argv[4];
            const auto frames=std::stoull(count,&end);
            if(end!=count.size()||!frames||frames>3600)throw std::invalid_argument("Frame count must be 1..3600");
            ov::RuntimeClock clock(host_clock());
            CaptureSink sink(std::string(argv[3])+"/last-frame.ppm");
            AudioCapture capture{std::string(argv[3])+"/audio-s16le-stereo-48000.pcm"};
            ov::QueuedAudioOutput audio(capture.device());
            status("Headless host capture: reference CPU renderer and PCM file, no hardware validation");
            ov::LaunchOptions options{argv[2],argv[3],frames};
            // OR2_HOST_FIXEDCLOCK=1: the wall-clock budgets of the game (the car reflection's
            // faces per frame) advance 1 ms per reading, so runs compare frame by frame.
            if(std::getenv("OR2_HOST_FIXEDCLOCK"))outrun::platform::dev_hooks().fixed_clock=true;
            // OR2_HOST_LOADER_THREAD=1: background file loading, as on the console (frames then depend on timing).
            if(std::getenv("OR2_HOST_LOADER_THREAD"))outrun::platform::retail_asset_loader_start();
            // OR2_HOST_ASSET_TRACE=1: every file read and decompression with its frame.
            static CaptureSink* traced=&sink;
            if(std::getenv("OR2_HOST_ASSET_TRACE"))outrun::platform::retail_asset_trace=[](const char* what,const char* name,std::size_t bytes,double ms){
                std::fprintf(stderr,"ASSET f%u %s %s %zu bytes %.2f ms\n",traced->frames()+1,what,name,bytes,ms);};
            // OR2_HOST_RENDER_THREAD=1: the console's render-thread recorder over the reference device.
            // OR2_HOST_RENDER_STAGES=2: with the separate stage for the deferred renderer work.
            if(std::getenv("OR2_HOST_RENDER_THREAD"))options.device_factory=[](std::uint32_t w,std::uint32_t h){
                const char* stages=std::getenv("OR2_HOST_RENDER_STAGES");
                return ov::make_threaded_device(ov::make_reference_scene_device,w,h,stages?unsigned(std::atoi(stages)):1u);};
            auto result=ov::launch_game(options,clock,sink,audio,[]{
                outrun::runtime::PadSnapshot pad;pad.connected=true;return pad;
            },status);
            audio.close();
            {std::string why;if(!ov::finish_render_thread(why)&&result.code==0)result={9,"render-thread",why,result.frames};}
            if(audio.last_error()<0)result={8,"audio-capture",std::to_string(audio.last_error()),result.frames};
            print_result(result);return result.code;
        }
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 2;}
    std::fprintf(stderr,"Usage: or2_vita_launcher --preflight <owned game directory>\n"
                        "       or2_vita_launcher --run <owned game directory> <separate state directory> <1..3600 frames>\n");
    return 2;
}
