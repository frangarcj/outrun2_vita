#include "threaded_device.hpp"
#include "platform/pc_dds.hpp"
#include "hardware_scene.hpp"
#ifdef __vita__
#include "vitagl_device.hpp"
#ifdef OR2_VITA_LIBPERF
#include "perf_cycles.hpp"
#endif
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <malloc.h>
#else
#include <chrono>
#include <execinfo.h>
#endif
#include <pthread.h>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <deque>
#include <exception>
#include <functional>
#include <map>
#include <mutex>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace outrun::vita {
namespace {
using platform::PcD3D9Device;
using platform::PcD3D9StateDevice;
using platform::PcVertexElement;
// Microseconds for the wait statistics.
std::uint64_t now_us(){
#ifdef __vita__
    return sceKernelGetProcessTimeWide();
#else
    return std::uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
}
// The scene interface the game thread's device offers: the console presents
// from the GPU; the host check wraps the CPU reference and hands its frame.
#ifdef __vita__
using SceneBase=HardwareScene;
#else
using SceneBase=SceneOutput;
#endif

#ifdef __vita__
// Diagnostics of render_thread.txt; measurement builds write them from a
// thread of their own, the others have no caller.
template<class... A> void report_line(const char* format,A... args){
#ifdef OR2_VITA_LIBPERF
    char text[320];std::snprintf(text,sizeof text,format,args...);perf::log("render_thread.txt",text);
#else
    (void)format;((void)args,...);
#endif
}
#endif

#ifndef OR2_VITA_SLOW
#define OR2_VITA_SLOW(name) ((void)0)   // host builds and normal builds: no meter
#endif
enum class Op : std::uint16_t {
    RenderState,Texture,StageState,SamplerState,Declaration,VertexShader,PixelShader,Stream,Indices,
    VertexConstants,PixelConstants,Light,LightEnable,Material,Fvf,Transform,Viewport,RenderTarget,
    DepthSurface,Clear,DrawIndexed,DrawUp,DrawIndexedUp,AddRef,Release,Unlock,UnlockRect,QueryIssue,
    SpriteTransform,SpriteBegin,SpriteDraw,SpriteEnd,BeginFrame,FinishScene,BlitFrame,Swap,Call,
    Surface,BufferUpdate,Defer,QueryPoll,CreateBuffer,CreateTexture,CreateDeclaration,CreateShader
};
struct Header { Op op; std::uint16_t reserved; std::uint32_t size; PcD3D9StateDevice* device; };

// A batch's storage only grows (no per-command zero fill); size is the used part.
struct Batch {
    std::vector<std::uint8_t> data;std::size_t size{};
    // Called for every recorded command: the growth stays out of line.
    [[gnu::always_inline]] std::uint8_t* reserve(std::size_t n){
        if(__builtin_expect(size+n>data.size(),0))grow(n);
        auto* at=data.data()+size;size+=n;return at;
    }
    [[gnu::noinline]] void grow(std::size_t n){data.resize(std::max<std::size_t>(data.size()*2,size+n+64u*1024u));}
};
// Commands are packed back to back in batches; readers copy every field out.
class Writer {
public:
    explicit Writer(Batch& out):out_(out){}
    void begin(Op op,PcD3D9StateDevice* device){start_=out_.size;const Header h{op,0,0,device};put(h);}
    template<class T> void put(const T& v){std::memcpy(out_.reserve(sizeof v),&v,sizeof v);}
    void bytes(const void* data,std::size_t n){put(std::uint32_t(n));if(n)std::memcpy(out_.reserve(n),data,n);}
    void end(){const auto size=std::uint32_t(out_.size-start_);std::memcpy(out_.data.data()+start_+offsetof(Header,size),&size,4);}
private:
    Batch& out_;std::size_t start_{};
};
class Reader {
public:
    explicit Reader(const std::uint8_t* p):p_(p){}
    template<class T> T get(){T v;std::memcpy(&v,p_,sizeof v);p_+=sizeof v;return v;}
    const std::uint8_t* bytes(std::uint32_t& n){n=get<std::uint32_t>();const auto* data=p_;p_+=n;return data;}
private:
    const std::uint8_t* p_;
};

struct CallBox { const std::function<void()>* body{};std::exception_ptr error;bool done{}; };

// The one render thread. Only the game thread produces commands.
class Worker {
public:
    // One instance with static storage: get() is a plain address, without the
    // initialization guard a function-local static tests on every command.
    // The stages: 0 runs the real (vitaGL) device; with two stages, 1 runs the
    // game thread's deferred renderer work and plain calls over a recorder
    // that feeds stage 0, so the state machine and the GL replay each have a core.
    static Worker& at(unsigned stage);
    Worker* next{};      // the stage this one's device records into (null: the real device)
    unsigned index{};
    bool running()const{return running_;}
    // vitaGL's runtime shader compiler and GXM setup run on this thread: it
    // needs an explicit stack (the emulator tolerates far less than the console).
    static constexpr std::size_t StackBytes=4u*1024u*1024u;
    void start(){
        if(running_)return;
#ifdef __vita__
        // Only pin the game thread (caller of front stage, where next!=nullptr) to Core 0,
        // so Stage 1 (Core 1) stays on Core 1 when it starts Stage 0 (Core 2).
        if(next)sceKernelChangeThreadCpuAffinityMask(SCE_KERNEL_THREAD_ID_SELF,SCE_KERNEL_CPU_MASK_USER_0);
#endif
        pthread_attr_t attr;
        int rc=pthread_attr_init(&attr);
        if(rc==0)rc=pthread_attr_setstacksize(&attr,StackBytes);
        if(rc==0)rc=pthread_create(&thread_,&attr,&Worker::entry,this);
        pthread_attr_destroy(&attr);
        if(rc!=0)throw std::runtime_error("render thread creation failed: "+std::to_string(rc));
        running_=true;
    }
    Batch& batch(){return current_;}
    void flush(){
        if(!current_.size)return;
        Batch next;
        {std::unique_lock lock{mutex_};
            // Loading a whole bank records megabytes: wait instead of queueing them all.
            done_.wait(lock,[&]{return queue_.size()<MaxQueued;});
            queue_.push_back(std::move(current_));if(!spare_.empty()){next=std::move(spare_.back());spare_.pop_back();}}
        current_=std::move(next);current_.size=0;
        work_.notify_one();
    }
    void flush_if_large(){if(current_.size>=512u*1024u)flush();}
    // Runs body on the render thread after everything queued before it.
    // Diagnostics: synchronous calls by name and the game thread's waits.
    struct SyncCount {const char* name;std::uint64_t calls,us;};
    std::vector<SyncCount> syncs_;std::uint64_t present_wait_us_{},presents_{};
    std::size_t shadow_bytes{}; // updated by the devices (game thread)
    void count(const char* name,std::uint64_t us){
        for(auto& c:syncs_)if(c.name==name){++c.calls;c.us+=us;return;}
        syncs_.push_back({name,1,us});
    }
    void report(){
#ifdef __vita__
        {
            const auto heap=mallinfo();std::size_t batches=current_.data.capacity(),count=1;
            {std::lock_guard lock{mutex_};for(const auto& b:spare_)batches+=b.data.capacity();for(const auto& b:queue_)batches+=b.data.capacity();count+=spare_.size()+queue_.size();}
            report_line("RENDER_THREAD stage=%u presents=%llu present_wait=%.3f ms/frame heap_used=%u batches=%u/%u bytes shadows=%u bytes\n",
                index,(unsigned long long)presents_,double(present_wait_us_)/1000.0/double(presents_),unsigned(heap.uordblks),unsigned(count),unsigned(batches),unsigned(shadow_bytes));
            for(const auto& c:syncs_)report_line("  sync %-28s %8.2f calls/frame %8.3f ms/frame\n",c.name,double(c.calls)/double(presents_),double(c.us)/1000.0/double(presents_));
        }
#else
        // Host check: what the game thread waited for, on request.
        if(std::getenv("OR2_RENDER_THREAD_STATS")){
            const double frames=double(frames_seen_>stats_from_?frames_seen_-stats_from_:1);
            std::fprintf(stderr,"RENDER_THREAD frames=%llu (statistics from %llu) deferred=%.1f/frame\n",(unsigned long long)frames_seen_,(unsigned long long)stats_from_,double(deferred_count_)/frames);
            for(const auto& c:syncs_)std::fprintf(stderr,"  sync %-28s %10.2f calls/frame %10.3f ms/frame\n",c.name,double(c.calls)/frames,double(c.us)/1000.0/frames);
            // Where the game thread waited: the callers of the waits, most frequent first.
            std::vector<std::pair<std::uint64_t,void*>> sites;
            for(const auto& site:sites_)sites.push_back({site.second,site.first});
            std::sort(sites.begin(),sites.end(),[](const auto& a,const auto& b){return a.first>b.first;});
            for(std::size_t i=0;i<sites.size()&&i<40;++i){
                char** names=backtrace_symbols(&sites[i].second,1);
                std::fprintf(stderr,"  wait site %8.2f/frame %s\n",double(sites[i].first)/frames,names?names[0]:"?");
                std::free(names);
            }
        }
#endif
        syncs_.clear();present_wait_us_=0;presents_=0;
    }
    std::uint64_t frames_seen_{},deferred_count_{},stats_from_{};   // game thread
    std::map<void*,std::uint64_t> sites_;
    // Host statistics start at frame OR2_RENDER_THREAD_STATS_FROM (the race).
    void frame_seen(){
        ++frames_seen_;
        static const std::uint64_t from=std::getenv("OR2_RENDER_THREAD_STATS_FROM")?std::strtoull(std::getenv("OR2_RENDER_THREAD_STATS_FROM"),nullptr,0):0;
        if(frames_seen_==from){syncs_.clear();sites_.clear();deferred_count_=0;stats_from_=from;}
    }
    void site(void* caller){
#ifndef __vita__
        ++sites_[caller];
#else
        (void)caller;
#endif
    }
    void call(const std::function<void()>& body){
        if(!running_){body();return;}
        CallBox box;box.body=&body;
        Writer w{current_};w.begin(Op::Call,nullptr);w.put(&box);w.end();flush();
        std::unique_lock lock{mutex_};done_.wait(lock,[&]{return box.done;});
        if(box.error)std::rethrow_exception(box.error);
    }
    bool present(std::string& error){
        Writer w{current_};w.begin(Op::Swap,nullptr);w.end();
        {std::lock_guard lock{mutex_};++frames_;}
        flush();
        const auto t0=now_us();
        std::unique_lock lock{mutex_};done_.wait(lock,[&]{return frames_<=1;});
        present_wait_us_+=now_us()-t0;
#ifdef OR2_VITA_LIBPERF
        if(++presents_==300){lock.unlock();report();lock.lock();} // measurement builds only
#else
        ++presents_;if(presents_==300){syncs_.clear();present_wait_us_=0;presents_=0;}
#endif
        if(!error_.empty()){error=error_;return false;}
        return true;
    }
    bool has_error()const{return has_error_.load(std::memory_order_relaxed);}
    std::string error(){
        if(__builtin_expect(has_error_.load(std::memory_order_acquire),0)){
            std::lock_guard lock{mutex_};if(!error_.empty())return error_;
        }
        return next?next->error():std::string{};
    }
    // Surfaces the game thread named before the render thread created them:
    // virtual handles, translated to the real handle by every command.
    static constexpr std::uint32_t VirtualSurface=0xc0000000u;
    std::uint32_t real(std::uint32_t h)const{if((h&0xf0000000u)!=VirtualSurface)return h;const auto r=surfaces_.find(h);return r==surfaces_.end()?0u:r->second;}
    std::map<std::uint32_t,std::uint32_t> surfaces_; // render thread only
    void fail(const std::string& what){std::lock_guard lock{mutex_};if(error_.empty()){error_=what;has_error_.store(true,std::memory_order_release);}}
    void stop(){
        if(!running_)return;
#ifndef __vita__
        report();
#endif
        flush();
        {std::lock_guard lock{mutex_};quit_=true;}
        work_.notify_one();pthread_join(thread_,nullptr);running_=false;
    }
private:
    static void* entry(void* self){static_cast<Worker*>(self)->loop();return nullptr;}
    void loop(){
#ifdef __vita__
        const int cpu_mask=(index==0)?SCE_KERNEL_CPU_MASK_USER_2:SCE_KERNEL_CPU_MASK_USER_1;
        const int aff_rc=sceKernelChangeThreadCpuAffinityMask(SCE_KERNEL_THREAD_ID_SELF,cpu_mask);
        // Keep Stage 1 (Core 1) at default user priority (160), strictly below AudioThread (152)
        // so AudioThread preempts Stage 1 immediately when Core 0 releases audio_mutex().
        if(index!=0)sceKernelChangeThreadPriority(SCE_KERNEL_THREAD_ID_SELF,160);
#endif
#ifdef OR2_VITA_LIBPERF
        if(!next)perf::start_thread(); // device zones count the cycles of the thread that runs the real device
        {SceKernelThreadInfo info{};info.size=sizeof info;const int rc=sceKernelGetThreadInfo(sceKernelGetThreadId(),&info);
            {
                report_line("RENDER_THREAD stage=%u stack rc=0x%08X size=%u requested=%u cpu_aff_rc=0x%08X mask=0x%08X prio=%d\n",
                    index,unsigned(rc),unsigned(info.stackSize),unsigned(StackBytes),unsigned(aff_rc),unsigned(info.currentCpuAffinityMask),int(info.currentPriority));}}
#endif
        for(;;){
            Batch work;
            const auto tw0=now_us();
            {std::unique_lock lock{mutex_};work_.wait(lock,[&]{return quit_||!queue_.empty();});
                if(queue_.empty())return;
                work=std::move(queue_.front());queue_.pop_front();
                if(queue_.size()+1u==MaxQueued)done_.notify_all();}
            const auto tw1=now_us();
            loop_wait_us_+=tw1-tw0;
            const std::uint8_t* const base=work.data.data();
            const std::size_t sz=work.size;
            for(std::size_t at=0;at<sz;){
                try{
                    while(at<sz){
                        Header h;std::memcpy(&h,base+at,sizeof h);
                        const std::size_t next_at=at+h.size;
                        execute(h,Reader{base+at+sizeof h});
                        at=next_at;
                    }
                }catch(const std::exception& e){fail(e.what());break;}
                catch(...){fail("render thread: non-standard exception");break;}
            }
            const auto tw2=now_us();
            loop_exec_us_+=tw2-tw1;
            work.size=0;
            if(work.data.capacity()<=MaxSpareBytes){std::lock_guard lock{mutex_};if(spare_.size()<MaxSpares)spare_.push_back(std::move(work));}
        }
    }
    [[gnu::always_inline]] inline void execute(const Header& h,Reader r);
    // Constant payloads are copied out of the batch into reused storage.
    const float* floats(const std::uint8_t* p,std::uint32_t n){
        if(n<=sizeof(scratch_buf_)){std::memcpy(scratch_buf_,p,n);return scratch_buf_;}
        scratch_.resize(n/4);std::memcpy(scratch_.data(),p,n);return scratch_.data();
    }
    float scratch_buf_[1024]{};
    std::vector<float> scratch_;
    std::vector<std::max_align_t> deferred_;
    PcD3D9StateDevice* last_err_dev_{nullptr};
    SceneOutput* last_err_out_{nullptr};
    std::uint64_t loop_wait_us_{},loop_exec_us_{},loop_swap_us_{},loop_frames_{};
    std::uint64_t swap_end_us_{},swap_wait_us_{},busy_us_{},busy_max_us_{};unsigned busy_over_{};
    void finished(CallBox* box,std::exception_ptr error){
        {std::lock_guard lock{mutex_};box->error=error;box->done=true;}
        done_.notify_all();
    }
    void frame_done(){{std::lock_guard lock{mutex_};--frames_;}done_.notify_all();}
    pthread_t thread_{};bool running_{},quit_{};
    std::mutex mutex_;std::condition_variable work_,done_;
    static constexpr std::size_t MaxQueued=8,MaxSpares=3,MaxSpareBytes=1536u*1024u;
    std::deque<Batch> queue_;std::vector<Batch> spare_;
    Batch current_;
    unsigned frames_{};std::string error_;std::atomic<bool> has_error_{false};
};

Worker worker_instances[2];
unsigned worker_stages=1;   // set when the device is made
inline Worker& Worker::at(unsigned stage){return worker_instances[stage];}

std::size_t up_vertices(std::uint32_t type,std::uint32_t count){
    switch(type){case 1:return count;case 2:return std::size_t(count)*2;case 3:return std::size_t(count)+1;
        case 4:return std::size_t(count)*3;case 5:case 6:return std::size_t(count)+2;default:return 0;}
}

inline void Worker::execute(const Header& h,Reader r){
    if(h.op==Op::Call){
        last_err_dev_=nullptr;last_err_out_=nullptr;
        auto* box=r.get<CallBox*>();std::exception_ptr error;
        try{(*box->body)();}catch(...){error=std::current_exception();}
        finished(box,error);return;
    }
    if(h.op==Op::Swap){
        std::string why;
        const auto ts0=now_us();
        // This stage's own work for the frame: neither waiting for commands nor in the swap.
        const auto busy=ts0-swap_end_us_-(loop_wait_us_-swap_wait_us_);
        if(swap_end_us_){busy_max_us_=std::max(busy_max_us_,busy);busy_over_+=busy>16000u;busy_us_+=busy;}
        if(next){if(!next->present(why))fail(why);}   // waits while the device stage is a frame behind
#ifdef __vita__
        else try{if(!swap_vitagl_buffers(why))fail(why);}catch(const std::exception& e){fail(e.what());}
#endif
        swap_end_us_=now_us();loop_swap_us_+=swap_end_us_-ts0;
        if(++loop_frames_==300){
#ifdef OR2_VITA_LIBPERF
            {
                report_line("STAGE_LOOP stage=%u wait=%.3f exec=%.3f swap=%.3f busy=%.3f ms/frame busy_max=%.2f over16=%u\n",
                    index,double(loop_wait_us_)/300000.0,double(loop_exec_us_)/300000.0,double(loop_swap_us_)/300000.0,
                    double(busy_us_)/300000.0,double(busy_max_us_)/1000.0,busy_over_);
            }
#endif
            loop_wait_us_=loop_exec_us_=loop_swap_us_=loop_frames_=0;busy_us_=busy_max_us_=0;busy_over_=0;
        }
        swap_wait_us_=loop_wait_us_;
        frame_done();return;
    }
    if(h.op==Op::Defer){
        // Work of the game thread in render order (PcD3D9Device::defer): its
        // bytes are copied out of the batch to aligned storage first.
        const auto run=r.get<PcD3D9Device::Deferred>();auto* side=r.get<PcD3D9Device*>();
        std::uint32_t n;const auto* p=r.bytes(n);
        deferred_.resize((n+sizeof(std::max_align_t)-1)/sizeof(std::max_align_t)+1);
        std::memcpy(deferred_.data(),p,n);
        try{run(*side,deferred_.data());}
        catch(const std::exception& e){fail(e.what());}
        catch(...){fail("render thread: non-standard exception in deferred work");}
        return;
    }
    auto& d=*h.device;
    switch(h.op){
        case Op::RenderState:{const auto s=r.get<std::uint32_t>();d.set_render_state(s,r.get<std::uint32_t>());break;}
        case Op::Texture:{const auto s=r.get<std::uint32_t>();d.set_texture(s,r.get<std::uint32_t>());break;}
        case Op::StageState:{const auto s=r.get<std::uint32_t>(),t=r.get<std::uint32_t>();d.set_texture_stage_state(s,t,r.get<std::uint32_t>());break;}
        case Op::SamplerState:{const auto s=r.get<std::uint32_t>(),t=r.get<std::uint32_t>();d.set_sampler_state(s,t,r.get<std::uint32_t>());break;}
        case Op::Declaration:d.set_vertex_declaration(r.get<std::uint32_t>());break;
        case Op::VertexShader:d.set_vertex_shader(r.get<std::uint32_t>());break;
        case Op::PixelShader:d.set_pixel_shader(r.get<std::uint32_t>());break;
        case Op::Stream:{const auto s=r.get<std::uint32_t>(),b=r.get<std::uint32_t>(),o=r.get<std::uint32_t>();d.set_stream_source(s,b,o,r.get<std::uint32_t>());break;}
        case Op::Indices:d.set_indices(r.get<std::uint32_t>());break;
        case Op::VertexConstants:{const auto start=r.get<std::uint32_t>();std::uint32_t n;const auto* p=r.bytes(n);
            d.set_vertex_shader_constant_f(start,floats(p,n),n/16);break;}
        case Op::PixelConstants:{const auto start=r.get<std::uint32_t>();std::uint32_t n;const auto* p=r.bytes(n);
            d.set_pixel_shader_constant_f(start,floats(p,n),n/16);break;}
        case Op::Light:{const auto i=r.get<std::uint32_t>();const auto l=r.get<std::array<std::uint32_t,26>>();d.set_light(i,l.data());break;}
        case Op::LightEnable:{const auto i=r.get<std::uint32_t>();d.light_enable(i,r.get<std::uint32_t>());break;}
        case Op::Material:{const auto m=r.get<std::array<float,17>>();d.set_material(m.data());break;}
        case Op::Fvf:d.set_fvf(r.get<std::uint32_t>());break;
        case Op::Transform:{const auto s=r.get<std::uint32_t>();const auto m=r.get<std::array<float,16>>();d.set_transform(s,m.data());break;}
        case Op::Viewport:{const auto v=r.get<std::array<std::uint32_t,6>>();d.set_viewport(v.data());break;}
        case Op::RenderTarget:{const auto i=r.get<std::uint32_t>();d.set_render_target(i,real(r.get<std::uint32_t>()));break;}
        case Op::DepthSurface:d.set_depth_stencil_surface(real(r.get<std::uint32_t>()));break;
        case Op::Clear:{const auto f=r.get<std::uint32_t>(),c=r.get<std::uint32_t>();const auto z=r.get<float>();d.clear(f,c,z,r.get<std::uint32_t>());break;}
        case Op::DrawIndexed:{const auto type=r.get<std::uint32_t>();const auto base=r.get<std::int32_t>();
            const auto min=r.get<std::uint32_t>(),vertices=r.get<std::uint32_t>(),start=r.get<std::uint32_t>(),count=r.get<std::uint32_t>();
            d.draw_indexed_primitive(type,base,min,vertices,start,count);break;}
        case Op::DrawUp:{const auto type=r.get<std::uint32_t>(),count=r.get<std::uint32_t>(),stride=r.get<std::uint32_t>();std::uint32_t n;
            const auto* p=r.bytes(n);d.draw_primitive_up(type,count,n?p:nullptr,stride);break;}
        case Op::DrawIndexedUp:{const auto type=r.get<std::uint32_t>(),min=r.get<std::uint32_t>(),vertices=r.get<std::uint32_t>(),count=r.get<std::uint32_t>();
            const auto format=r.get<std::uint32_t>(),stride=r.get<std::uint32_t>();std::uint32_t ni,nv;
            const auto* indices=r.bytes(ni);const auto* data=r.bytes(nv);
            d.draw_indexed_primitive_up(type,min,vertices,count,ni?indices:nullptr,format,nv?data:nullptr,stride);break;}
        case Op::AddRef:d.add_ref(real(r.get<std::uint32_t>()));break;
        case Op::Release:d.release(real(r.get<std::uint32_t>()));break;
        case Op::Unlock:d.unlock(r.get<std::uint32_t>());break;
        case Op::UnlockRect:d.unlock_rect(real(r.get<std::uint32_t>()));break;
        case Op::Surface:{const auto handle=r.get<std::uint32_t>(),cube=r.get<std::uint32_t>(),texture=r.get<std::uint32_t>(),face=r.get<std::uint32_t>(),level=r.get<std::uint32_t>();
            const auto surface=cube?d.get_cube_map_surface(texture,face,level):d.get_surface_level(texture,level);
            if(!surface)fail("render thread: surface creation failed");
            surfaces_[handle]=surface;break;}
        case Op::BufferUpdate:{const auto buffer=r.get<std::uint32_t>(),offset=r.get<std::uint32_t>();std::uint32_t n;const auto* p=r.bytes(n);
            auto* target=d.lock(buffer,offset,n,0);
            if(!target){fail("render thread: buffer update outside its buffer");break;}
            std::memcpy(target,p,n);d.unlock(buffer);break;}
        // Resources the recorder has already named (take_handle).
        case Op::CreateBuffer:{const auto handle=r.get<std::uint32_t>(),index=r.get<std::uint32_t>();const auto a=r.get<std::array<std::uint32_t,4>>();
            OR2_VITA_SLOW("create buffer");
            d.place_next(handle);
            const auto made=index?d.create_index_buffer(a[0],a[1],a[2],a[3]):d.create_vertex_buffer(a[0],a[1],a[2],a[3]);
            d.place_next(0);
            if(made!=handle)fail("render thread: buffer creation failed");
            break;}
        case Op::CreateTexture:{const auto handle=r.get<std::uint32_t>();auto q=r.get<platform::PcTextureFileRequest>();
            std::uint32_t n;q.data=r.bytes(n);
            OR2_VITA_SLOW("create texture");
            d.place_next(handle);const auto made=d.create_texture_from_file(q);d.place_next(0);
            if(made!=handle)fail("render thread: texture creation failed");
            break;}
        case Op::CreateDeclaration:{const auto handle=r.get<std::uint32_t>();std::uint32_t n;const auto* p=r.bytes(n);
            std::vector<PcVertexElement> elements(n/sizeof(PcVertexElement));std::memcpy(elements.data(),p,n);
            d.place_next(handle);const auto made=d.create_vertex_declaration(elements.data());d.place_next(0);
            if(made!=handle)fail("render thread: vertex declaration creation failed");
            break;}
        case Op::CreateShader:{const auto handle=r.get<std::uint32_t>(),pixel=r.get<std::uint32_t>();std::uint32_t n;const auto* p=r.bytes(n);
            std::vector<std::uint32_t> tokens(n/4u);std::memcpy(tokens.data(),p,n);
            d.place_next(handle);const auto made=pixel?d.create_pixel_shader(tokens.data()):d.create_vertex_shader(tokens.data());d.place_next(0);
            if(made!=handle)fail("render thread: shader creation failed");
            break;}
        case Op::QueryIssue:{const auto q=r.get<std::uint32_t>();d.query_issue(q,r.get<std::uint32_t>());break;}
        case Op::QueryPoll:{   // GetData of the query as issued up to here, published for the game thread
            const auto q=r.get<std::uint32_t>(),epoch=r.get<std::uint32_t>();auto* slot=r.get<std::atomic<std::uint64_t>*>();
            std::uint32_t samples=0;const auto status=d.query_get_data(q,samples);
            slot->store((std::uint64_t(epoch&0x7fffffffu)<<33)|(std::uint64_t(status?1u:0u)<<32)|samples,std::memory_order_release);break;}
        case Op::SpriteTransform:{const auto m=r.get<std::array<float,16>>();if(auto* s=d.sprite())s->set_transform(m.data());break;}
        case Op::SpriteBegin:{const auto f=r.get<std::uint32_t>();if(auto* s=d.sprite())s->begin(f);break;}
        case Op::SpriteDraw:{const auto texture=r.get<std::uint32_t>(),present=r.get<std::uint32_t>();
            const auto rect=r.get<std::array<std::int32_t,4>>();const auto center=r.get<std::array<float,3>>(),position=r.get<std::array<float,3>>();
            const auto colour=r.get<std::uint32_t>();
            if(auto* s=d.sprite())s->draw(texture,present&1?rect.data():nullptr,present&2?center.data():nullptr,present&4?position.data():nullptr,colour);break;}
        case Op::SpriteEnd:if(auto* s=d.sprite())s->end();break;
        case Op::BeginFrame:if(auto* g=dynamic_cast<HardwareScene*>(&d))g->begin_gpu_frame();break;
        case Op::FinishScene:if(auto* g=dynamic_cast<HardwareScene*>(&d))g->finish_gpu_scene();break;
        case Op::BlitFrame:{std::string why;auto* g=dynamic_cast<HardwareScene*>(&d);
            if(!g||!g->blit_gpu_frame(why))fail(why.empty()?"GPU presentation blit failed":why);break;}
        default:fail("render thread: unknown command "+std::to_string(unsigned(h.op)));break;
    }
    // Device errors also surface without an exception (CPU reference paths).
    if(h.op==Op::DrawIndexed||h.op==Op::BlitFrame){
        if(next){
            if(__builtin_expect(next->has_error(),0)){const auto e=next->error();if(!e.empty())fail(e);}
        }else{
            if(h.device!=last_err_dev_){last_err_dev_=h.device;last_err_out_=dynamic_cast<SceneOutput*>(&d);}
            if(last_err_out_){const auto e=last_err_out_->scene_error();if(!e.empty())fail(e);}
        }
    }
}

// The device deferred work runs with (PcD3D9Device::defer), on the render
// thread: every call goes straight to the real device. Surfaces the game
// thread named keep their virtual handles in the work's arguments.
class RenderSideDevice final:public PcD3D9Device {
public:
    void bind(PcD3D9StateDevice* real,Worker* worker){d_=real;w_=worker;out_=dynamic_cast<SceneOutput*>(real);}
    std::uint32_t create_vertex_buffer(std::uint32_t n,std::uint32_t u,std::uint32_t f,std::uint32_t p)override{return d_->create_vertex_buffer(n,u,f,p);}
    std::uint32_t create_index_buffer(std::uint32_t n,std::uint32_t u,std::uint32_t f,std::uint32_t p)override{return d_->create_index_buffer(n,u,f,p);}
    std::uint8_t* lock(std::uint32_t b,std::uint32_t o,std::uint32_t s,std::uint32_t f)override{return d_->lock(b,o,s,f);}
    void unlock(std::uint32_t b)override{d_->unlock(b);}
    std::uint32_t buffer_size(std::uint32_t b)override{return d_->buffer_size(b);}
    std::uint32_t create_vertex_declaration(const PcVertexElement* e)override{return d_->create_vertex_declaration(e);}
    std::uint32_t create_vertex_shader(const std::uint32_t* t)override{return d_->create_vertex_shader(t);}
    void set_vertex_shader_constant_f(std::uint32_t s,const float* v,std::uint32_t n)override{d_->set_vertex_shader_constant_f(s,v,n);}
    std::uint32_t create_texture_from_file(const platform::PcTextureFileRequest& q)override{return d_->create_texture_from_file(q);}
    void add_ref(std::uint32_t o)override{d_->add_ref(real(o));}
    void release(std::uint32_t o)override{d_->release(real(o));}
    std::uint32_t get_render_state(std::uint32_t s)override{return d_->get_render_state(s);}
    void set_render_state(std::uint32_t s,std::uint32_t v)override{d_->set_render_state(s,v);}
    std::uint32_t get_texture(std::uint32_t s)override{return d_->get_texture(s);}
    void set_texture(std::uint32_t s,std::uint32_t t)override{d_->set_texture(s,t);}
    std::uint32_t get_texture_stage_state(std::uint32_t s,std::uint32_t t)override{return d_->get_texture_stage_state(s,t);}
    void set_texture_stage_state(std::uint32_t s,std::uint32_t t,std::uint32_t v)override{d_->set_texture_stage_state(s,t,v);}
    std::uint32_t get_sampler_state(std::uint32_t s,std::uint32_t t)override{return d_->get_sampler_state(s,t);}
    void set_sampler_state(std::uint32_t s,std::uint32_t t,std::uint32_t v)override{d_->set_sampler_state(s,t,v);}
    std::uint32_t draw_indexed_primitive(std::uint32_t type,std::int32_t base,std::uint32_t min,std::uint32_t vertices,std::uint32_t start,std::uint32_t count)override{
        const auto r=d_->draw_indexed_primitive(type,base,min,vertices,start,count);
        if(w_->next){
            if(__builtin_expect(w_->next->has_error(),0)){const auto e=w_->next->error();if(!e.empty())throw std::runtime_error(e);}
        }else if(out_){
            const auto e=out_->scene_error();if(!e.empty())throw std::runtime_error(e);
        }
        return r;}
    void set_vertex_declaration(std::uint32_t v)override{d_->set_vertex_declaration(v);}
    void set_vertex_shader(std::uint32_t v)override{d_->set_vertex_shader(v);}
    void set_stream_source(std::uint32_t s,std::uint32_t b,std::uint32_t o,std::uint32_t st)override{d_->set_stream_source(s,b,o,st);}
    void set_indices(std::uint32_t b)override{d_->set_indices(b);}
    std::uint32_t create_pixel_shader(const std::uint32_t* t)override{return d_->create_pixel_shader(t);}
    void set_pixel_shader(std::uint32_t v)override{d_->set_pixel_shader(v);}
    void set_pixel_shader_constant_f(std::uint32_t s,const float* v,std::uint32_t n)override{d_->set_pixel_shader_constant_f(s,v,n);}
    std::uint32_t get_declaration(std::uint32_t v,PcVertexElement* out)override{return d_->get_declaration(v,out);}
    void set_light(std::uint32_t i,const std::uint32_t* l)override{d_->set_light(i,l);}
    void light_enable(std::uint32_t i,std::uint32_t on)override{d_->light_enable(i,on);}
    void set_material(const float m[17])override{d_->set_material(m);}
    void draw_indexed_primitive_up(std::uint32_t type,std::uint32_t min,std::uint32_t vertices,std::uint32_t count,const void* indices,
        std::uint32_t format,const void* data,std::uint32_t stride)override{d_->draw_indexed_primitive_up(type,min,vertices,count,indices,format,data,stride);}
    std::uint32_t get_render_target(std::uint32_t i)override{return d_->get_render_target(i);}
    void set_render_target(std::uint32_t i,std::uint32_t h)override{d_->set_render_target(i,real(h));}
    std::uint32_t get_depth_stencil_surface()override{return d_->get_depth_stencil_surface();}
    void set_depth_stencil_surface(std::uint32_t h)override{d_->set_depth_stencil_surface(real(h));}
    void clear(std::uint32_t f,std::uint32_t c,float z,std::uint32_t s)override{d_->clear(f,c,z,s);}
    void get_viewport(std::uint32_t out[6])override{d_->get_viewport(out);}
    void set_viewport(const std::uint32_t v[6])override{d_->set_viewport(v);}
    void draw_primitive_up(std::uint32_t type,std::uint32_t count,const void* data,std::uint32_t stride)override{d_->draw_primitive_up(type,count,data,stride);}
    void set_fvf(std::uint32_t v)override{d_->set_fvf(v);}
    void set_transform(std::uint32_t s,const float m[16])override{d_->set_transform(s,m);}
    bool texture_level_size(std::uint32_t t,std::uint32_t l,std::uint32_t& w,std::uint32_t& h)override{return d_->texture_level_size(t,l,w,h);}
    platform::PcD3DXSprite* sprite()override{return d_->sprite();}
    std::uint32_t create_cube_texture(std::uint32_t e,std::uint32_t l,std::uint32_t u,std::uint32_t f,std::uint32_t p)override{return d_->create_cube_texture(e,l,u,f,p);}
    std::uint32_t create_texture(std::uint32_t w,std::uint32_t h,std::uint32_t l,std::uint32_t u,std::uint32_t f,std::uint32_t p)override{return d_->create_texture(w,h,l,u,f,p);}
    std::uint32_t create_depth_stencil_surface(std::uint32_t w,std::uint32_t h,std::uint32_t f,std::uint32_t m,std::uint32_t q,std::uint32_t dd)override{return d_->create_depth_stencil_surface(w,h,f,m,q,dd);}
    std::uint32_t get_cube_map_surface(std::uint32_t c,std::uint32_t face,std::uint32_t l)override{return d_->get_cube_map_surface(c,face,l);}
    std::uint32_t get_surface_level(std::uint32_t t,std::uint32_t l)override{return d_->get_surface_level(t,l);}
    std::uint8_t* lock_rect(std::uint32_t s,std::uint32_t& pitch)override{return d_->lock_rect(real(s),pitch);}
    void unlock_rect(std::uint32_t s)override{d_->unlock_rect(real(s));}
    std::uint32_t create_occlusion_query()override{return d_->create_occlusion_query();}
    void query_issue(std::uint32_t q,std::uint32_t f)override{d_->query_issue(q,f);}
    std::uint32_t query_get_data(std::uint32_t q,std::uint32_t& samples)override{return d_->query_get_data(q,samples);}
private:
    std::uint32_t real(std::uint32_t h)const{return w_->real(h);}
    PcD3D9StateDevice* d_{};Worker* w_{};SceneOutput* out_{};
};

class ThreadedDevice;
class ThreadedSprite final:public platform::PcD3DXSprite {
public:
    explicit ThreadedSprite(ThreadedDevice& d):d_(d){}
    void set_transform(const float m[16])override;
    void begin(std::uint32_t flags)override;
    void draw(std::uint32_t texture,const std::int32_t* rect,const float* center,const float* position,std::uint32_t colour)override;
    void end()override;
private:
    ThreadedDevice& d_;
    platform::PcD3DXSpriteStates states_{};   // what Begin/End change on the real device, for the recorder's copy
};

class ThreadedDevice final:public PcD3D9StateDevice,public SceneBase {
public:
    ThreadedDevice(Worker& stage,const SceneDeviceFactory& make,std::uint32_t w,std::uint32_t h):w_(stage),width_(w),height_(h),sprite_(*this){
        auto& worker=w_;worker.start();
        worker.call([&]{
            real_=make(w,h);side_.bind(real_.get(),&w_);
            presentation_=dynamic_cast<SceneOutput&>(*real_).presentation_target();
            target_=real_->get_render_target(0);real_->release(target_);
            depth_=real_->get_depth_stencil_surface();real_->release(depth_);
            real_->get_viewport(viewport_);has_sprite_=real_->sprite()!=nullptr;
        });
    }
    ~ThreadedDevice()override{
        try{w_.call([&]{real_.reset();});}catch(...){}
    }
    // ---- recording helpers (game thread)
    Writer record(Op op){Writer w{w_.batch()};w.begin(op,real_.get());return w;}
    void done(Writer& w){w.end();w_.flush_if_large();}
    // A fixed-size command: one reservation, then the header and each
    // argument copied in place (the layout Writer produces field by field).
    template<class... T> void send(Op op,const T&... args){
        const std::size_t total=sizeof(Header)+(sizeof(T)+...+0u);
        auto& worker=w_;
        auto* at=worker.batch().reserve(total);
        const Header h{op,0,std::uint32_t(total),real_.get()};
        std::memcpy(at,&h,sizeof h);at+=sizeof h;
        ((std::memcpy(at,&args,sizeof args),at+=sizeof args),...);
        worker.flush_if_large();
    }
    // Shader constants: start register, byte count, n rows of four floats.
    void send_constants(Op op,std::uint32_t start,const float* d,std::uint32_t n){
        const std::uint32_t bytes=n*16u;const std::size_t total=sizeof(Header)+8u+bytes;
        auto& worker=w_;
        auto* at=worker.batch().reserve(total);
        const Header h{op,0,std::uint32_t(total),real_.get()};
        std::memcpy(at,&h,sizeof h);std::memcpy(at+sizeof h,&start,4);std::memcpy(at+sizeof h+4,&bytes,4);
        if(bytes)std::memcpy(at+sizeof h+8,d,bytes);
        worker.flush_if_large();
    }
    template<class F> auto sync(F&& body,const char* name=__builtin_FUNCTION())->decltype(body()){
        using R=decltype(body());
        const auto t0=now_us();
        struct Count {Worker& w;const char* name;std::uint64_t t0;~Count(){w.count(name,now_us()-t0);}} counted{w_,name,t0};
        if constexpr(std::is_void_v<R>){w_.call(std::function<void()>{[&]{body();}});}
        else{R result{};w_.call(std::function<void()>{[&]{result=body();}});return result;}
    }
    // ---- render order (PcD3D9Device::defer)
    // Deferred work changes the real device's state and the renderer's own
    // data behind this copy: the next Get, drain or hold waits for it and
    // takes the states over. While the game thread holds the render order,
    // the work runs before defer_raw returns.
    void defer_raw(Deferred run,void* payload,std::size_t bytes)override{
        ++w_.deferred_count_;
        if(hold_){w_.site(__builtin_return_address(0));sync([&]{run(side_,payload);pull();},"deferred work (held)");stale_=false;return;}
        auto w=record(Op::Defer);w.put(run);w.put(static_cast<PcD3D9Device*>(&side_));w.bytes(payload,bytes);done(w);
        stale_=true;
    }
#ifdef __vita__
    bool defers()const override{return true;}
#else
    // Host check: OR2_HOST_NO_DEFER=1 keeps every renderer call on the game thread (recorded one by one).
    bool defers()const override{static const bool on=std::getenv("OR2_HOST_NO_DEFER")==nullptr;return on;}
#endif
    void drain()override{refresh("drain",__builtin_return_address(0));}
    void hold(bool on)override{
        if(!on){--hold_;return;}
        if(hold_++==0)refresh("hold",__builtin_return_address(0));
    }
    void refresh(const char* why,void* caller){
        if(!stale_)return;
        w_.site(caller);
        sync([&]{pull();},why);stale_=false;
    }
    void pull(){   // render thread, inside a sync call
        render=real_->render;sampler=real_->sampler;stage=real_->stage;textures=real_->textures;
        declaration=real_->declaration;vertex_shader=real_->vertex_shader;pixel_shader=real_->pixel_shader;
        streams=real_->streams;indices=real_->indices;vs_constants=real_->vs_constants;ps_constants=real_->ps_constants;
    }
    std::uint32_t get_render_state(std::uint32_t s)override{refresh("get_render_state",__builtin_return_address(0));return PcD3D9StateDevice::get_render_state(s);}
    std::uint32_t get_texture(std::uint32_t s)override{refresh("get_texture",__builtin_return_address(0));return PcD3D9StateDevice::get_texture(s);}
    std::uint32_t get_texture_stage_state(std::uint32_t s,std::uint32_t t)override{refresh("get_texture_stage_state",__builtin_return_address(0));return PcD3D9StateDevice::get_texture_stage_state(s,t);}
    std::uint32_t get_sampler_state(std::uint32_t s,std::uint32_t t)override{refresh("get_sampler_state",__builtin_return_address(0));return PcD3D9StateDevice::get_sampler_state(s,t);}
    // ---- SceneOutput / HardwareScene
    std::string scene_error()const override{return w_.error();}
    std::uint32_t presentation_target()const override{return presentation_;}
#ifdef __vita__
    void begin_gpu_frame()override{send(Op::BeginFrame);}
    void finish_gpu_scene()override{send(Op::FinishScene);}
    bool blit_gpu_frame(std::string& error)override{
        if(const auto e=w_.error();!e.empty()){error=e;return false;}
        send(Op::BlitFrame);return true;
    }
    bool blit_gpu_rgba(const RgbaFrame& frame,std::string& error)override{
        return sync([&]{return dynamic_cast<HardwareScene&>(*real_).blit_gpu_rgba(frame,error);});
    }
#else
    // The reference frame, once everything recorded for it has been drawn.
    RgbaFrame cpu_frame()const override{
        w_.frame_seen();
        return const_cast<ThreadedDevice*>(this)->sync([&]{return dynamic_cast<SceneOutput&>(*real_).cpu_frame();});
    }
#endif
    // ---- resources
    // Buffers and textures are created without waiting: their handles come
    // from a block the real device reserved. A failure then stops the render
    // thread with an error. The other objects are rare and wait.
    std::uint32_t reserve_handles(std::uint32_t count)override{return sync([&]{return real_->reserve_handles(count);});}
    std::uint32_t take_handle(){
        if(placed_handle_)return std::exchange(placed_handle_,0u);   // named by the recorder before this one
        if(!reserved_left_){reserved_=reserve_handles(ReservedHandles);if(!reserved_)return 0;reserved_left_=ReservedHandles;}
        --reserved_left_;return reserved_++;
    }
    std::uint32_t create_buffer(std::uint32_t index,std::uint32_t n,std::uint32_t u,std::uint32_t f,std::uint32_t p){
        const auto h=take_handle();
        if(!h)return 0;
        send(Op::CreateBuffer,h,index,std::array<std::uint32_t,4>{n,u,f,p});return created_buffer(h,n,u);
    }
    std::uint32_t create_vertex_buffer(std::uint32_t n,std::uint32_t u,std::uint32_t f,std::uint32_t p)override{
        return create_buffer(0,n,u,f,p);}
    std::uint32_t create_index_buffer(std::uint32_t n,std::uint32_t u,std::uint32_t f,std::uint32_t p)override{
        return create_buffer(1,n,u,f,p);}
    // Locks write into a shadow copy here; unlock sends the locked range. Only
    // this thread writes buffer bytes (through locks), so a new buffer's shadow
    // is its zero contents and a kept shadow stays exact. D3DUSAGE_DYNAMIC
    // buffers keep theirs until the game's last reference; others drop it at
    // unlock and a later lock reads the bytes back (rare).
    std::uint8_t* lock(std::uint32_t b,std::uint32_t o,std::uint32_t s,std::uint32_t f)override{
        auto shadow=shadows_.find(b);
        if(shadow==shadows_.end()){
            const auto info=buffers_.find(b);
            if(info==buffers_.end())return sync([&]{return real_->lock(b,o,s,f);});
            Shadow copy;copy.bytes.resize(info->second.size);
            if(info->second.written){
                const auto size=info->second.size;
                const bool ok=sync([&]{auto* p=real_->lock(b,0,size,0);if(!p)return false;
                    std::memcpy(copy.bytes.data(),p,size);real_->unlock(b);return true;});
                if(!ok)return nullptr;
            }
            w_.shadow_bytes+=copy.bytes.size();
            shadow=shadows_.emplace(b,std::move(copy)).first;
        }
        auto& c=shadow->second;
        if(o>c.bytes.size()||s>c.bytes.size()-o)return nullptr; // as the real device
        const std::uint32_t end=s?o+s:std::uint32_t(c.bytes.size());
        if(c.locked){c.lo=std::min(c.lo,o);c.hi=std::max(c.hi,end);}else{c.lo=o;c.hi=end;c.locked=true;}
        return c.bytes.data()+o;
    }
    void unlock(std::uint32_t b)override{
        const auto shadow=shadows_.find(b);
        if(shadow==shadows_.end()||!shadow->second.locked){send(Op::Unlock,b);return;}
        auto& c=shadow->second;c.locked=false;
        auto w=record(Op::BufferUpdate);w.put(b);w.put(c.lo);w.bytes(c.bytes.data()+c.lo,c.hi-c.lo);done(w);
        auto& info=buffers_[b];info.written=true;
        if(!info.dynamic){w_.shadow_bytes-=c.bytes.size();shadows_.erase(shadow);}
    }
    std::uint32_t buffer_size(std::uint32_t b)override{
        const auto info=buffers_.find(b);if(info!=buffers_.end())return info->second.size;
        return sync([&]{return real_->buffer_size(b);});}
    std::size_t debug_stencil_nonzero()const override{return const_cast<ThreadedDevice*>(this)->sync([&]{return real_->debug_stencil_nonzero();});}
    std::array<int,4> debug_stencil_box()const override{return const_cast<ThreadedDevice*>(this)->sync([&]{return real_->debug_stencil_box();});}
    std::uint64_t debug_colour_sum()const override{return const_cast<ThreadedDevice*>(this)->sync([&]{return real_->debug_colour_sum();});}
    std::size_t debug_shaded()const override{return const_cast<ThreadedDevice*>(this)->sync([&]{return real_->debug_shaded();});}
    std::uint32_t create_vertex_declaration(const PcVertexElement* e)override{
        const auto h=e?take_handle():0u;
        if(!h)return 0;
        static_assert(std::is_trivially_copyable_v<PcVertexElement>);
        auto& dst=declarations_[h];dst.clear();
        for(const auto* p=e;;++p){dst.push_back(*p);if(p->stream==platform::PcDeclEndStream)break;}
        auto w=record(Op::CreateDeclaration);w.put(h);w.bytes(dst.data(),dst.size()*sizeof dst[0]);done(w);return h;
    }
    std::uint32_t create_shader(std::uint32_t pixel,const std::uint32_t* t){
        if(!t)return 0;
        std::size_t n=2;while(t[n-1]!=0xffffu){if(++n>0x10002u)return 0;}   // version .. end token
        const auto h=take_handle();
        if(!h)return 0;
        auto w=record(Op::CreateShader);w.put(h);w.put(pixel);w.bytes(t,n*4u);done(w);return h;
    }
    std::uint32_t create_vertex_shader(const std::uint32_t* t)override{return create_shader(0,t);}
    std::uint32_t create_texture_from_file(const platform::PcTextureFileRequest& q)override{
        if(!q.data||!q.size)return 0;
        const auto h=take_handle();
        if(!h)return 0;
        static_assert(std::is_trivially_copyable_v<platform::PcTextureFileRequest>);
        auto w=record(Op::CreateTexture);w.put(h);w.put(q);w.bytes(q.data,q.size);done(w);
        std::uint32_t width,height;const auto count=platform::pc_d3dx_texture_levels(q,width,height);
        if(count){
            auto& sizes=levels_[h];sizes.clear();
            for(std::uint32_t l=0;l<count&&l<16u;++l)sizes.push_back({std::max(1u,width>>l),std::max(1u,height>>l)});
            remember_level0(h);
        }
        return h;
    }
    std::uint32_t create_pixel_shader(const std::uint32_t* t)override{return create_shader(1,t);}
    std::uint32_t get_declaration(std::uint32_t d,PcVertexElement* out)override{
        auto it=declarations_.find(d);
        if(it!=declarations_.end()){
            if(out)std::copy(it->second.begin(),it->second.end(),out);
            return std::uint32_t(it->second.size());
        }
        std::vector<PcVertexElement> fetched;
        const auto n=sync([&]{
            const auto count=real_->get_declaration(d,nullptr);
            if(count){fetched.resize(count);real_->get_declaration(d,fetched.data());}
            return count;
        });
        if(n){
            declarations_.emplace(d,fetched);
            if(out)std::copy(fetched.begin(),fetched.end(),out);
        }
        return n;
    }
    // Level sizes are fixed at creation: answered here for known textures.
    bool texture_level_size(std::uint32_t t,std::uint32_t l,std::uint32_t& w,std::uint32_t& h)override{
        if(l==0u&&t<level0_.size()&&level0_[t].first){
            w=level0_[t].first;h=level0_[t].second;return true;
        }
        auto sizes=levels_.find(t);
        if(sizes==levels_.end()){
            sync([&]{remember_levels(t);});
            sizes=levels_.find(t);
            if(sizes==levels_.end()||sizes->second.empty()){levels_.erase(t);w=h=0;return false;}
        }
        if(l>=sizes->second.size()){w=h=0;return false;}
        w=sizes->second[l].first;h=sizes->second[l].second;return true;
    }
    std::uint32_t create_cube_texture(std::uint32_t e,std::uint32_t l,std::uint32_t u,std::uint32_t f,std::uint32_t p)override{return sync([&]{return remember_levels(real_->create_cube_texture(e,l,u,f,p));});}
    std::uint32_t create_texture(std::uint32_t w,std::uint32_t h,std::uint32_t l,std::uint32_t u,std::uint32_t f,std::uint32_t p)override{return sync([&]{return remember_levels(real_->create_texture(w,h,l,u,f,p));});}
    std::uint32_t create_depth_stencil_surface(std::uint32_t w,std::uint32_t h,std::uint32_t f,std::uint32_t m,std::uint32_t q,std::uint32_t d)override{
        return sync([&]{const auto s=real_->create_depth_stencil_surface(w,h,f,m,q,d);if(s)sizes_[s]={w,h};return s;});}
    // Surfaces get a virtual handle per (texture, face, level) at once; the
    // render thread creates/references the real one and translates. A
    // surface's size is its level's (SetRenderTarget's viewport reset).
    std::uint32_t get_cube_map_surface(std::uint32_t c,std::uint32_t face,std::uint32_t l)override{return surface(true,c,face,l);}
    std::uint32_t get_surface_level(std::uint32_t t,std::uint32_t l)override{return surface(false,t,0,l);}
    std::uint8_t* lock_rect(std::uint32_t s,std::uint32_t& pitch)override{return sync([&]{return real_->lock_rect(w_.real(s),pitch);});}
    void unlock_rect(std::uint32_t s)override{send(Op::UnlockRect,s);}
    std::uint32_t create_occlusion_query()override{return sync([&]{return real_->create_occlusion_query();});}
    // Occlusion results never make the game thread wait on the console: each
    // GetData queues a poll in render order and answers with what the last
    // poll of the query as issued now found (D3DGETDATA's "not yet", 1, until
    // one has). The host checks read the result at once, as the direct device.
    // result: epoch (31 bits), "not yet" bit, samples; a query never issued answers 0 samples at once.
    struct QueryState {std::atomic<std::uint64_t> result{0};std::uint32_t epoch{};};
    std::map<std::uint32_t,std::unique_ptr<QueryState>> queries_;
    QueryState& query_state(std::uint32_t q){auto& s=queries_[q];if(!s)s=std::make_unique<QueryState>();return *s;}
    static bool async_queries(){
#ifdef __vita__
        return true;
#else
        static const bool on=std::getenv("OR2_HOST_ASYNC_QUERY")!=nullptr;return on;
#endif
    }
    void query_issue(std::uint32_t q,std::uint32_t f)override{
        if(f&1u)++query_state(q).epoch;   // D3DISSUE_END: a new result is on its way
        send(Op::QueryIssue,q,f);
    }
    std::uint32_t query_get_data(std::uint32_t q,std::uint32_t& samples)override{
        if(!async_queries())return sync([&]{return real_->query_get_data(q,samples);});
        auto& state=query_state(q);
        const auto found=state.result.load(std::memory_order_acquire);
        send(Op::QueryPoll,q,state.epoch,&state.result);
        if(std::uint32_t(found>>33)!=(state.epoch&0x7fffffffu)||((found>>32)&1u))return 1u;
        samples=std::uint32_t(found);return 0u;
    }
    // Buffers count the game's own references: at zero it can no longer lock
    // the handle (bindings may keep the object alive on the render thread).
    void add_ref(std::uint32_t o)override{send(Op::AddRef,o);if(auto i=buffers_.find(o);i!=buffers_.end())++i->second.refs;}
    void release(std::uint32_t o)override{
        send(Op::Release,o);
        if(auto i=buffers_.find(o);i!=buffers_.end()&&--i->second.refs==0){
            if(auto c=shadows_.find(o);c!=shadows_.end()){w_.shadow_bytes-=c->second.bytes.size();shadows_.erase(c);}
            buffers_.erase(i);}
    }
    // ---- state: the local copy answers every Get; the real device replays the Set
    void set_render_state(std::uint32_t s,std::uint32_t v)override{
        if(!stale_&&s<render.size()&&render[s]==v)return;
        PcD3D9StateDevice::set_render_state(s,v);send(Op::RenderState,s,v);
    }
    void set_texture(std::uint32_t s,std::uint32_t t)override{
        if(!stale_&&s<textures.size()&&textures[s]==t)return;
        PcD3D9StateDevice::set_texture(s,t);send(Op::Texture,s,t);
    }
    void set_texture_stage_state(std::uint32_t s,std::uint32_t t,std::uint32_t v)override{
        if(!stale_&&s<stage.size()&&t<stage[s].size()&&stage[s][t]==v)return;
        PcD3D9StateDevice::set_texture_stage_state(s,t,v);send(Op::StageState,s,t,v);
    }
    void set_sampler_state(std::uint32_t s,std::uint32_t t,std::uint32_t v)override{
        if(!stale_&&s<sampler.size()&&t<sampler[s].size()&&sampler[s][t]==v)return;
        PcD3D9StateDevice::set_sampler_state(s,t,v);send(Op::SamplerState,s,t,v);
    }
    void set_vertex_declaration(std::uint32_t d)override{
        if(!stale_&&declaration==d)return;
        PcD3D9StateDevice::set_vertex_declaration(d);send(Op::Declaration,d);
    }
    void set_vertex_shader(std::uint32_t s)override{
        if(!stale_&&vertex_shader==s)return;
        PcD3D9StateDevice::set_vertex_shader(s);send(Op::VertexShader,s);
    }
    void set_pixel_shader(std::uint32_t s)override{
        if(!stale_&&pixel_shader==s)return;
        PcD3D9StateDevice::set_pixel_shader(s);send(Op::PixelShader,s);
    }
    void set_stream_source(std::uint32_t s,std::uint32_t b,std::uint32_t o,std::uint32_t st)override{
        if(!stale_&&s<streams.size()&&streams[s].buffer==b&&streams[s].offset==o&&streams[s].stride==st)return;
        PcD3D9StateDevice::set_stream_source(s,b,o,st);send(Op::Stream,s,b,o,st);
    }
    void set_indices(std::uint32_t b)override{
        if(!stale_&&indices==b)return;
        PcD3D9StateDevice::set_indices(b);send(Op::Indices,b);
    }
    void set_vertex_shader_constant_f(std::uint32_t start,const float* d,std::uint32_t n)override{
        if(!stale_&&d&&n&&start<vs_constants.size()){
            const auto count=std::min<std::uint32_t>(n,std::uint32_t(vs_constants.size()-start));
            if(std::memcmp(vs_constants[start].data(),d,std::size_t(count)*16u)==0)return;
        }
        PcD3D9StateDevice::set_vertex_shader_constant_f(start,d,n);send_constants(Op::VertexConstants,start,d,n);
    }
    void set_pixel_shader_constant_f(std::uint32_t start,const float* d,std::uint32_t n)override{
        if(!stale_&&d&&n&&start<ps_constants.size()){
            const auto count=std::min<std::uint32_t>(n,std::uint32_t(ps_constants.size()-start));
            if(std::memcmp(ps_constants[start].data(),d,std::size_t(count)*16u)==0)return;
        }
        PcD3D9StateDevice::set_pixel_shader_constant_f(start,d,n);send_constants(Op::PixelConstants,start,d,n);
    }
    void set_light(std::uint32_t i,const std::uint32_t* l)override{
        PcD3D9StateDevice::set_light(i,l);std::array<std::uint32_t,26> v;std::copy(l,l+26,v.begin());send(Op::Light,i,v);}
    void light_enable(std::uint32_t i,std::uint32_t on)override{PcD3D9StateDevice::light_enable(i,on);send(Op::LightEnable,i,on);}
    void set_material(const float m[17])override{PcD3D9StateDevice::set_material(m);std::array<float,17> v;std::copy(m,m+17,v.begin());send(Op::Material,v);}
    void set_fvf(std::uint32_t v)override{
        if(!stale_&&fvf_==v)return;
        PcD3D9StateDevice::set_fvf(v);send(Op::Fvf,v);
    }
    void set_transform(std::uint32_t s,const float m[16])override{
        PcD3D9StateDevice::set_transform(s,m);std::array<float,16> v;std::copy(m,m+16,v.begin());send(Op::Transform,s,v);}
    void set_viewport(const std::uint32_t v[6])override{
        if(!stale_&&std::memcmp(viewport_,v,sizeof viewport_)==0)return;
        PcD3D9StateDevice::set_viewport(v);std::array<std::uint32_t,6> a;std::copy(v,v+6,a.begin());send(Op::Viewport,a);
    }
    std::uint32_t get_render_target(std::uint32_t index)override{if(index!=0u)return 0u;add_ref(target_);return target_;}
    std::uint32_t get_depth_stencil_surface()override{add_ref(depth_);return depth_;}
    void set_render_target(std::uint32_t index,std::uint32_t h)override{
        send(Op::RenderTarget,index,h);
        if(index!=0u||h==0u)return; // the real device reports the invalid call
        target_=h;
        // D3D9 resets the viewport to the whole new target.
        std::uint32_t w=width_,ht=height_;
        if(h!=presentation_){const auto s=sizes_.find(h);if(s==sizes_.end()){w_.fail("render target of unknown size");return;}w=s->second.first;ht=s->second.second;}
        const float one=1.f;std::uint32_t max_z;std::memcpy(&max_z,&one,4);
        viewport_[0]=0;viewport_[1]=0;viewport_[2]=w;viewport_[3]=ht;viewport_[4]=0;viewport_[5]=max_z;
    }
    void set_depth_stencil_surface(std::uint32_t h)override{send(Op::DepthSurface,h);depth_=h;}
    void clear(std::uint32_t f,std::uint32_t c,float z,std::uint32_t s)override{send(Op::Clear,f,c,z,s);}
    std::uint32_t draw_indexed_primitive(std::uint32_t type,std::int32_t base,std::uint32_t min,std::uint32_t vertices,std::uint32_t start,std::uint32_t count)override{
        send(Op::DrawIndexed,type,base,min,vertices,start,count);return 0;}
    void draw_primitive_up(std::uint32_t type,std::uint32_t count,const void* data,std::uint32_t stride)override{
        auto w=record(Op::DrawUp);w.put(type);w.put(count);w.put(stride);w.bytes(data,data?up_vertices(type,count)*stride:0);done(w);}
    void draw_indexed_primitive_up(std::uint32_t type,std::uint32_t min,std::uint32_t vertices,std::uint32_t count,const void* indices,
        std::uint32_t format,const void* data,std::uint32_t stride)override{
        const std::size_t total=type==4?std::size_t(count)*3:(type==5||type==6)?std::size_t(count)+2:0;
        const std::size_t index_bytes=indices?total*(format==0x66u?4u:2u):0;
        // Copy every vertex an index can name, not just [min, min+vertices).
        std::size_t used=std::size_t(min)+vertices;
        if(indices)for(std::size_t i=0;i<total;++i)used=std::max<std::size_t>(used,std::size_t(format==0x66u?static_cast<const std::uint32_t*>(indices)[i]:static_cast<const std::uint16_t*>(indices)[i])+1);
        auto w=record(Op::DrawIndexedUp);w.put(type);w.put(min);w.put(vertices);w.put(count);w.put(format);w.put(stride);
        w.bytes(indices,index_bytes);w.bytes(data,data?used*stride:0);done(w);
    }
    platform::PcD3DXSprite* sprite()override{return has_sprite_?&sprite_:nullptr;}
private:
    std::uint32_t remember_levels(std::uint32_t texture){ // render thread, inside a sync call
        if(!texture)return 0;auto& sizes=levels_[texture];sizes.clear();
        std::uint32_t w,h;for(std::uint32_t l=0;l<16&&real_->texture_level_size(texture,l,w,h);++l)sizes.push_back({w,h});
        remember_level0(texture);
        return texture;
    }
    void remember_level0(std::uint32_t texture){
        const auto& sizes=levels_[texture];
        if(sizes.empty()||texture>=65536u)return;
        if(texture>=level0_.size())level0_.resize(texture+1u,{0u,0u});
        level0_[texture]=sizes[0];
    }
    std::uint32_t surface(bool cube,std::uint32_t texture,std::uint32_t face,std::uint32_t level){
        std::uint32_t w,h;if(!texture_level_size(texture,level,w,h))return 0; // no such level: as the real device
        const auto key=(std::uint64_t(texture)<<16)|(std::uint64_t(cube)<<15)|(face<<8)|level;
        auto handle=surface_handles_.find(key);
        if(handle==surface_handles_.end())handle=surface_handles_.emplace(key,Worker::VirtualSurface|++next_surface_).first;
        sizes_[handle->second]={w,h};
        send(Op::Surface,handle->second,std::uint32_t(cube),texture,face,level);
        return handle->second;
    }
    std::uint32_t created_buffer(std::uint32_t b,std::uint32_t size,std::uint32_t usage){
        if(b)buffers_[b]={size,1,(usage&0x200u)!=0,false}; // D3DUSAGE_DYNAMIC
        return b;
    }
    struct Shadow {std::vector<std::uint8_t> bytes;std::uint32_t lo{},hi{};bool locked{};};
    struct BufferInfo {std::uint32_t size,refs;bool dynamic,written;};
    std::map<std::uint32_t,Shadow> shadows_;
    std::map<std::uint32_t,BufferInfo> buffers_;
    std::map<std::uint32_t,std::vector<PcVertexElement>> declarations_;
    std::map<std::uint32_t,std::vector<std::pair<std::uint32_t,std::uint32_t>>> levels_;
    std::vector<std::pair<std::uint32_t,std::uint32_t>> level0_;
    std::map<std::uint64_t,std::uint32_t> surface_handles_;
    inline static std::uint32_t next_surface_=0;
    static constexpr std::uint32_t ReservedHandles=2048;
    std::uint32_t reserved_{},reserved_left_{};
    Worker& w_;
    std::unique_ptr<PcD3D9StateDevice> real_;
    RenderSideDevice side_;
    bool stale_{};unsigned hold_{};   // game thread
    std::uint32_t width_,height_,presentation_{},target_{},depth_{};
    bool has_sprite_{};
    std::map<std::uint32_t,std::pair<std::uint32_t,std::uint32_t>> sizes_;
    ThreadedSprite sprite_;
    friend class ThreadedSprite;
};

void ThreadedSprite::set_transform(const float m[16]){std::array<float,16> v;std::copy(m,m+16,v.begin());d_.send(Op::SpriteTransform,v);}
// The real sprite's Begin and End change render and stage states inside the
// real device. A recorder whose copy of the states is exact (no deferred work
// runs behind it: the device stage's recorder, read by the deferred renderer
// work of the stage before) takes the same changes; one whose copy is renewed
// from the real device on demand does not need them.
namespace {
struct StateCopy {
    ThreadedDevice& d;
    std::uint32_t get_render_state(std::uint32_t s){return d.PcD3D9StateDevice::get_render_state(s);}
    void set_render_state(std::uint32_t s,std::uint32_t v){d.PcD3D9StateDevice::set_render_state(s,v);}
    std::uint32_t get_texture_stage_state(std::uint32_t s,std::uint32_t t){return d.PcD3D9StateDevice::get_texture_stage_state(s,t);}
    void set_texture_stage_state(std::uint32_t s,std::uint32_t t,std::uint32_t v){d.PcD3D9StateDevice::set_texture_stage_state(s,t,v);}
};
}
void ThreadedSprite::begin(std::uint32_t flags){
    d_.send(Op::SpriteBegin,flags);
    if(!d_.stale_){StateCopy copy{d_};states_.begin(copy,flags);}
}
void ThreadedSprite::draw(std::uint32_t texture,const std::int32_t* rect,const float* center,const float* position,std::uint32_t colour){
    std::array<std::int32_t,4> r{};std::array<float,3> c{},p{};
    if(rect)std::copy(rect,rect+4,r.begin());if(center)std::copy(center,center+3,c.begin());if(position)std::copy(position,position+3,p.begin());
    const std::uint32_t present=(rect?1u:0u)|(center?2u:0u)|(position?4u:0u);
    d_.send(Op::SpriteDraw,texture,present,r,c,p,colour);
    d_.textures[0]=0xffffffffu;
}
void ThreadedSprite::end(){
    d_.send(Op::SpriteEnd);
    if(!d_.stale_){StateCopy copy{d_};states_.end(copy);}
}
}

std::unique_ptr<platform::PcD3D9StateDevice> make_threaded_device(SceneDeviceFactory real,std::uint32_t w,std::uint32_t h,unsigned stages){
    if(stages<2){worker_stages=1;return std::make_unique<ThreadedDevice>(Worker::at(0),real,w,h);}
    // Two stages: the recorder the game thread talks to replays on stage 1
    // into a second recorder, whose commands stage 0 replays on the real device.
    worker_stages=2;
    Worker::at(0).index=0;Worker::at(1).index=1;Worker::at(1).next=&Worker::at(0);
    return std::make_unique<ThreadedDevice>(Worker::at(1),[real](std::uint32_t dw,std::uint32_t dh)->std::unique_ptr<platform::PcD3D9StateDevice>{
        return std::make_unique<ThreadedDevice>(Worker::at(0),real,dw,dh);},w,h);
}
namespace {
Worker& front_worker(){return Worker::at(worker_stages-1);}
}
bool render_thread_active(){return front_worker().running();}
bool render_thread_present(std::string& error){return front_worker().present(error);}
#ifdef __vita__
#ifndef OR2_VITA_RENDER_STAGES
#define OR2_VITA_RENDER_STAGES 2
#endif
std::unique_ptr<platform::PcD3D9StateDevice> make_threaded_vitagl_device(std::uint32_t w,std::uint32_t h){
    return make_threaded_device([](std::uint32_t dw,std::uint32_t dh)->std::unique_ptr<platform::PcD3D9StateDevice>{return make_vitagl_device(dw,dh);},w,h,OR2_VITA_RENDER_STAGES);}
bool finish_render_thread(std::string& error){
    auto& device=Worker::at(0);
    if(!device.running())return finish_vitagl_session(error);
    bool ok=false;
    try{
        if(worker_stages>1)Worker::at(1).call([]{});   // everything recorded has reached the device stage
        device.call([&]{ok=finish_vitagl_session(error);});
    }catch(const std::exception& e){error=e.what();ok=false;}
    const auto failed=front_worker().error();
    if(worker_stages>1)Worker::at(1).stop();
    device.stop();
    if(ok&&!failed.empty()){error=failed;ok=false;}
    return ok;
}
#else
bool finish_render_thread(std::string& error){
    auto& device=Worker::at(0);
    if(!device.running())return true;
    const auto failed=front_worker().error();
    if(worker_stages>1)Worker::at(1).stop();
    device.stop();
    if(!failed.empty()){error=failed;return false;}
    return true;
}
#endif
}
