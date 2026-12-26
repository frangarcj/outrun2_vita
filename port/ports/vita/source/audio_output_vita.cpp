#include "audio_output.hpp"
#include <psp2/audioout.h>

namespace outrun::vita {
namespace {
int open_port(void*,unsigned frames,unsigned rate) {
    const int port=sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN,
        static_cast<int>(frames),static_cast<int>(rate),SCE_AUDIO_OUT_MODE_STEREO);
    if(port<0)return port;
    int volume[2]={SCE_AUDIO_VOLUME_0DB,SCE_AUDIO_VOLUME_0DB};
    const int result=sceAudioOutSetVolume(port,
        static_cast<SceAudioOutChannelFlag>(SCE_AUDIO_VOLUME_FLAG_L_CH|SCE_AUDIO_VOLUME_FLAG_R_CH),volume);
    if(result<0){sceAudioOutReleasePort(port);return result;}
    return port;
}
int play_block(void*,int port,const std::int16_t* stereo) {
    const int result=sceAudioOutOutput(port,stereo);
    if(result<0)return result;
    // Keep the submitted storage alive and unchanged through playback. This
    // conservative first backend drains each block; pipeline tuning comes later.
    return sceAudioOutOutput(port,nullptr);
}
int close_port(void*,int port) {
    const int drained=sceAudioOutOutput(port,nullptr);
    const int released=sceAudioOutReleasePort(port);
    return drained<0?drained:released;
}
}
AudioDevice native_audio_device(){return {nullptr,open_port,play_block,close_port};}
}
