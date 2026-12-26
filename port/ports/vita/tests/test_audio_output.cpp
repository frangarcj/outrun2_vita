#include "audio_output.hpp"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <vector>

using outrun::vita::AudioDevice;
using outrun::vita::QueuedAudioOutput;
namespace {
unsigned checks=0;
void check(bool ok,const char* message){++checks;if(!ok)throw std::runtime_error(message);}
template<class F> void until(F f) {
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(!f()) {
        if(std::chrono::steady_clock::now()>deadline)throw std::runtime_error("worker timeout");
        std::this_thread::yield();
    }
}
std::vector<std::int16_t> pcm(std::size_t frames,std::size_t offset=0) {
    std::vector<std::int16_t> data(frames*2);
    for(std::size_t i=0;i<frames;++i){
        data[2*i]=static_cast<std::int16_t>((offset+i)%30000);
        data[2*i+1]=static_cast<std::int16_t>(-data[2*i]);
    }
    return data;
}
struct Fake {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::int16_t> captured;
    int open_result=7,play_result=0,close_result=0;
    unsigned opened=0,played=0,closed=0;
    bool unblocked=false,active=false,closed_active=false,throw_play=false;
    static int open(void* user,unsigned frames,unsigned rate) {
        auto& s=*static_cast<Fake*>(user);
        if(frames!=QueuedAudioOutput::BlockFrames || rate!=48000)return -100;
        ++s.opened;return s.open_result;
    }
    static int play(void* user,int port,const std::int16_t* data) {
        auto& s=*static_cast<Fake*>(user);
        if(port!=7 || !data)return -101;
        std::unique_lock<std::mutex> lock(s.mutex);
        ++s.played;s.active=true;
        s.captured.insert(s.captured.end(),data,data+QueuedAudioOutput::BlockFrames*2);
        s.changed.notify_all();
        if(!s.changed.wait_for(lock,std::chrono::seconds(2),[&s]{return s.unblocked;})){
            s.active=false;return -102;
        }
        s.active=false;
        if(s.throw_play)throw std::runtime_error("injected driver exception");
        return s.play_result;
    }
    static int close(void* user,int port) {
        auto& s=*static_cast<Fake*>(user);
        std::lock_guard<std::mutex> lock(s.mutex);
        if(port!=7)return -103;
        ++s.closed;s.closed_active|=s.active;return s.close_result;
    }
    AudioDevice device(){return {this,open,play,close};}
    void wait_played(unsigned n){
        std::unique_lock<std::mutex> lock(mutex);
        if(!changed.wait_for(lock,std::chrono::seconds(2),[this,n]{return played>=n;}))
            throw std::runtime_error("device did not receive a block");
    }
    void release(){std::lock_guard<std::mutex> lock(mutex);unblocked=true;changed.notify_all();}
    std::vector<std::int16_t> samples(){std::lock_guard<std::mutex> lock(mutex);return captured;}
};
void queue_order() {
    Fake f;QueuedAudioOutput a(f.device());std::string error;
    check(!a.submit({},error),"closed output rejected");
    check(a.open(error),"open");check(error.empty(),"open clears error");
    check(!a.open(error),"duplicate open refused");
    check(!a.submit({1},error),"odd sample count refused");
    check(a.submitted_frames()==0 && a.queued_frames()==0,"invalid input is atomic");
    check(a.submit({},error),"empty valid input");
    check(a.submit(pcm(511),error),"partial block accepted");
    check(a.queued_frames()==511 && a.submitted_frames()==511,"partial accounting");
    check(a.submit(pcm(1,511),error),"complete block");f.wait_played(1);
    check(a.queued_frames()==512,"in-flight block counted while device is blocked");
    check(!a.submit(pcm(8192),error),"overflow refused");
    check(a.submitted_frames()==512,"overflow does not advance counter");
    check(a.submit(pcm(7680,512),error),"remaining capacity usable without device finishing");
    check(a.queued_frames()==8192 && a.submitted_frames()==8192,"bounded queue full");
    check(!a.submit(pcm(1),error),"one frame over capacity refused");
    f.release();until([&]{return a.queued_frames()==0 || a.last_error();});
    check(a.last_error()==0,"no worker error");
    auto expected=pcm(8192);
    check(f.samples()==expected,"no reordering, channel swap or truncation");
    std::size_t offset=8192;
    for(unsigned i=0;i<40;++i) {
        const auto part=pcm(512,offset);offset+=512;
        check(a.submit(part,error),"submit across ring wrap");
        expected.insert(expected.end(),part.begin(),part.end());
        until([&]{return a.queued_frames()==0 || a.last_error();});
    }
    check(f.samples()==expected,"multiple complete ring wraps preserve PCM");
    check(a.submitted_frames()==offset,"submitted counter counts accepted frames");
    a.close();a.close();
    check(f.closed==1 && !f.closed_active,"close is idempotent and follows playback");
    check(a.queued_frames()==0,"close clears queued data");
}
void reopen() {
    Fake f;QueuedAudioOutput a(f.device());std::string error;
    check(a.open(error),"first open");check(a.submit(pcm(31),error),"short tail");
    a.close();check(f.played==0,"closing discards incomplete tail explicitly");
    check(a.open(error),"reopen");
    check(a.submitted_frames()==0 && a.queued_frames()==0,"reopen resets counters and tail");
    f.release();check(a.submit(pcm(512,400),error),"new generation input");
    until([&]{return a.queued_frames()==0 || a.last_error();});
    check(f.samples()==pcm(512,400),"no old samples after reopen");
    a.close();check(f.opened==2 && f.closed==2,"one release for each opened port");
}
void failures() {
    std::string error;
    {QueuedAudioOutput a({});check(!a.open(error),"missing backend refused");}
    {Fake f;f.open_result=-42;QueuedAudioOutput a(f.device());
     check(!a.open(error) && a.last_error()==-42,"open error preserved");a.close();
     check(f.closed==0,"failed open is not released as a port");}
    {Fake f;f.play_result=-43;f.release();QueuedAudioOutput a(f.device());
     check(a.open(error),"open for output failure");check(a.submit(pcm(512),error),"asynchronous submit");
     until([&]{return a.last_error()!=0;});
     check(a.last_error()==-43,"play failure visible");
     check(!a.submit(pcm(1),error),"no silent success after worker failure");
     a.close();check(f.closed==1,"error path releases port");}
    {Fake f;f.close_result=-44;QueuedAudioOutput a(f.device());
     check(a.open(error),"open for close failure");a.close();
     check(a.last_error()==-44,"void close still records failure");}
    {Fake f;f.throw_play=true;f.release();QueuedAudioOutput a(f.device());
     check(a.open(error),"open for exception");check(a.submit(pcm(512),error),"submit before exception");
     until([&]{return a.last_error()!=0;});
     check(!a.submit({},error),"driver exception makes output fail closed");a.close();}
}
void close_in_flight() {
    Fake f;QueuedAudioOutput a(f.device());std::string error;
    check(a.open(error),"open for in-flight close");
    check(a.submit(pcm(1024),error),"queued and in-flight data");f.wait_played(1);
    std::atomic<bool> started{false};
    std::thread stop([&]{started=true;a.close();});
    until([&]{return started.load();});
    f.release();stop.join();
    check(!f.closed_active && f.closed==1,"worker is joined before port release");
    check(a.queued_frames()==0,"close removes pending audio");
}
}
int main(){
    try {
        queue_order();reopen();failures();close_in_flight();
        std::printf("Queued Vita audio: PASS; %u checks (fake blocking device; no hardware claim)\n",checks);
        return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"FAIL audio: %s\n",e.what());return 1;}
}
