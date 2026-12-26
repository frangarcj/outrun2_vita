#include "audio_output.hpp"
#include <algorithm>
#include <cstdio>
#include <limits>
#include <stdexcept>
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#endif

namespace outrun::vita {
namespace {
bool fail(std::string& error,const char* stage,int code) {
    char text[160];
    std::snprintf(text,sizeof(text),"Vita audio %s failed (%d)",stage,code);
    error=text;
    return false;
}
}
QueuedAudioOutput::~QueuedAudioOutput(){close();}

bool QueuedAudioOutput::open(std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    error.clear();
    if(port_>=0 || thread_.joinable())return fail(error,"already open",-1);
    if(!device_.open || !device_.play || !device_.close)return fail(error,"missing backend",-1);
    head_=size_=in_flight_=0;
    submitted_=0;error_=0;
    const int port=device_.open(device_.user,BlockFrames,48000);
    if(port<0){error_=port;return fail(error,"open",port);}
    port_=port;stopping_=false;
    try {
        thread_=std::thread(&QueuedAudioOutput::worker,this);
    } catch(const std::exception& e) {
        stopping_=true;error_=-1;
        device_.close(device_.user,port_);port_=-1;
        error="Vita audio worker: "+std::string(e.what());
        return false;
    }
    return true;
}

bool QueuedAudioOutput::submit(const std::vector<std::int16_t>& stereo,std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    error.clear();
    if(port_<0 || stopping_)return fail(error,"closed",-1);
    if(error_)return fail(error,"worker",error_);
    if(stereo.size()%2)return fail(error,"incomplete stereo frame",-1);
    const auto frames=stereo.size()/2;
    if(frames>CapacityFrames-size_-in_flight_)return fail(error,"queue capacity",-1);
    if(frames>std::numeric_limits<std::uint64_t>::max()-submitted_)
        return fail(error,"frame counter overflow",-1);
    // Validate the whole submission before changing either channel or counter.
    const auto tail=(head_+size_)%CapacityFrames;
    const auto first=std::min(frames,CapacityFrames-tail);
    std::copy_n(stereo.begin(),first*2,queue_.begin()+tail*2);
    std::copy(stereo.begin()+first*2,stereo.end(),queue_.begin());
    size_+=frames;submitted_+=frames;
    if(frames)ready_.notify_one();
    return true;
}

void QueuedAudioOutput::worker() noexcept {
#ifdef __vita__
    sceKernelChangeThreadCpuAffinityMask(SCE_KERNEL_THREAD_ID_SELF, SCE_KERNEL_CPU_MASK_USER_1);
    sceKernelChangeThreadPriority(SCE_KERNEL_THREAD_ID_SELF, 152);
#endif
    try {
        for(;;) {
            {
                std::unique_lock<std::mutex> lock(mutex_);
                ready_.wait(lock,[this]{return stopping_ || size_>=BlockFrames;});
                if(stopping_)break;
                const auto first=std::min(BlockFrames,CapacityFrames-head_);
                std::copy_n(queue_.begin()+head_*2,first*2,block_.begin());
                std::copy_n(queue_.begin(),(BlockFrames-first)*2,block_.begin()+first*2);
                head_=(head_+BlockFrames)%CapacityFrames;
                size_-=BlockFrames;in_flight_=BlockFrames;
            }
            // The device may block; no producer/game mutex is held here.
            const int result=device_.play(device_.user,port_,block_.data());
            {
                std::lock_guard<std::mutex> lock(mutex_);
                in_flight_=0;
                if(result<0){error_=result;break;}
            }
        }
    } catch(...) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_=-1;in_flight_=0;
    }
}

void QueuedAudioOutput::close() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_=true;
        ready_.notify_one();
    }
    if(thread_.joinable())thread_.join();
    std::lock_guard<std::mutex> lock(mutex_);
    if(port_>=0) {
        const int result=device_.close(device_.user,port_);
        if(result<0 && !error_)error_=result;
        port_=-1;
    }
    // Closing deliberately discards queued/tail frames; no old audio on reopen.
    head_=size_=in_flight_=0;
}
std::uint64_t QueuedAudioOutput::submitted_frames() const {
    std::lock_guard<std::mutex> lock(mutex_);return submitted_;
}
std::size_t QueuedAudioOutput::queued_frames() const {
    std::lock_guard<std::mutex> lock(mutex_);return size_+in_flight_;
}
int QueuedAudioOutput::last_error() const {
    std::lock_guard<std::mutex> lock(mutex_);return error_;
}
}
