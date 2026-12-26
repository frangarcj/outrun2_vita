#include "vitagl_device.hpp"
#include "gpu_shader_source.hpp"
#include "gpu_vertex_program.hpp"
#include "gpu_up_program.hpp"
#include "gpu_point_program.hpp"
#include "gpu_index_range_cache.hpp"
#include "gpu_clear_history.hpp"
#include "gpu_arena_banks.hpp"
#include "gpu_uniform_cache.hpp"
#include "perf_cycles.hpp"
#include "threaded_device.hpp"
#ifdef OR2_VITA_GPU_DIAGNOSTICS
#include "gxm_draw_trace.hpp"
#endif
#include "pc_cg_pixels.hpp"
#include <atomic>
#include <list>
#include <psp2/kernel/threadmgr.h>
#include <thread>
#include <mutex>
#include <vitaGL.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/io/stat.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <sstream>
#include <set>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace outrun::vita {
// Pinned vitaGL exports its context but no shutdown API. End its current
// scene explicitly before draining/destroying GXM; glFinish can open a scene.
extern "C" SceGxmContext* gxm_context;
// Pinned vitaGL emits this fragment notification at every actual EndScene.
// Rendering is owned by one thread, shared by the loading and game devices.
extern "C" SceGxmNotification query_fence;
namespace {
// The Device whose last applied fixed-function state is current in the
// shared context. Any other GL state change (clears, blits, queries, target
// changes, another Device) clears it, forcing the next draw to apply all.
const void* gl_fixed_owner=nullptr;
// The program last selected through this file. vitaGL's clears and blits may
// switch programs internally: those boundaries forget it with the fixed state.
GLuint gl_current_program=0;
std::array<GLuint,16> gl_bound_tex{};
int gl_active_unit=-1;
const void* gl_tex_owner=nullptr;
GLuint gl_array_buf=0,gl_elem_buf=0xffffffffu,gl_current_vao=0;
void forget_gl_textures(){gl_bound_tex.fill(0);gl_active_unit=-1;gl_tex_owner=nullptr;}
void forget_gl_buffers(){gl_array_buf=0;gl_elem_buf=0xffffffffu;}
inline void bind_vao(GLuint v){if(gl_current_vao!=v){glBindVertexArray(v);gl_current_vao=v;gl_elem_buf=0xffffffffu;}}
void forget_gl_state(){gl_fixed_owner=nullptr;gl_current_program=0;bind_vao(0);}
inline void bind_array_buf(GLuint b){if(gl_array_buf!=b){glBindBuffer(GL_ARRAY_BUFFER,b);gl_array_buf=b;}}
inline void bind_elem_buf(GLuint b){if(gl_elem_buf!=b){glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,b);gl_elem_buf=b;}}
inline void bind_tex_unit(unsigned unit,GLuint tex){
    if(gl_bound_tex[unit]==tex)return;
    if(gl_active_unit!=int(unit)){glActiveTexture(GL_TEXTURE0+unit);gl_active_unit=int(unit);}
    glBindTexture(GL_TEXTURE_2D,tex);gl_bound_tex[unit]=tex;
}
// The Device whose framebuffer binding (bind_target) and whose indexed vertex
// arrays are current in the shared context. Presentation blits, another
// Device and immediate draws take them away; the owner then binds again.
// false: every draw binds everything again (reference for image comparisons).
#ifdef OR2_VITA_NO_DRAW_CACHES
constexpr bool draw_caches=false;
#else
constexpr bool draw_caches=true;
#endif
const void* gl_target_owner=nullptr;
const void* gl_streams_owner=nullptr;
// Mirror of vitaGL's enabled vertex arrays (all start disabled; only this file
// changes them). Leaving unchanged arrays alone keeps vitaGL's vertex layout
// version, so an identical next layout can reuse its patched vertex program.
unsigned gl_enabled_attribs=0;
void enable_attrib(unsigned r){if(!(gl_enabled_attribs&(1u<<r))){glEnableVertexAttribArray(r);gl_enabled_attribs|=1u<<r;}}
void retire_attribs(unsigned wanted){
    for(unsigned r=0;r<16;++r)if(gl_enabled_attribs&~wanted&(1u<<r))glDisableVertexAttribArray(r);
    gl_enabled_attribs&=wanted;
}
using namespace platform;
using namespace platform::d3d9;
#ifdef OR2_VITA_WIDESCREEN
#ifndef OR2_VITA_DISPLAY_W
#define OR2_VITA_DISPLAY_W 720u
#endif
#ifndef OR2_VITA_DISPLAY_H
#define OR2_VITA_DISPLAY_H 408u
#endif
constexpr unsigned DisplayW=OR2_VITA_DISPLAY_W;
constexpr unsigned DisplayH=OR2_VITA_DISPLAY_H;
#else
constexpr unsigned DisplayW=960u;
constexpr unsigned DisplayH=544u;
#endif
constexpr unsigned DisplayUiW=((DisplayH*4u+2u)/3u+1u)&~1u;
constexpr unsigned DisplayUiX=(DisplayW-DisplayUiW)/2u;
bool initialized=false;
void require(bool ok,const char* message){if(!ok)throw std::runtime_error(std::string("Vita GPU: ")+message);}
void require(bool ok,const std::string& message){if(!ok)throw std::runtime_error("Vita GPU: "+message);}
void check_gl(const char* stage){const auto e=glGetError();if(e!=GL_NO_ERROR)require(false,std::string(stage)+" GL error "+std::to_string(e));}
// The pipelines this console has built, so that the next start builds them
// together while a menu loads and not one by one (5 to 35 ms each) in a race.
// The file is written on the console from its own use; nothing is packaged.
struct SavedPipeline {std::uint32_t native{},cubes{},blend{};std::string vertex,fragment;};
class PipelineFile {
public:
    static constexpr const char* Path="ux0:data/outrun2-vita/pipelines.bin";
    static constexpr char Magic[9]="OR2PIPE1";
    static constexpr std::size_t MaxRecords=512,MaxText=256u*1024u;
    // Reads the records; a damaged or truncated tail is dropped from the file.
    std::vector<SavedPipeline> load(){
        std::string data;
        if(auto* in=std::fopen(Path,"rb")){char part[4096];for(std::size_t n;(n=std::fread(part,1,sizeof part,in))!=0;)data.append(part,n);std::fclose(in);}
        std::vector<SavedPipeline> out;std::size_t at=8,good=0;
        if(data.size()>=8&&!data.compare(0,8,Magic)){
            good=8;
            while(out.size()<MaxRecords&&data.size()-at>=20u){
                std::uint32_t h[5];std::memcpy(h,data.data()+at,sizeof h);at+=sizeof h;
                if(h[3]>MaxText||h[4]>MaxText||data.size()-at<std::size_t(h[3])+h[4])break;
                out.push_back({h[0],h[1],h[2],data.substr(at,h[3]),data.substr(at+h[3],h[4])});
                at+=std::size_t(h[3])+h[4];good=at;
            }
        }
        if(good!=data.size()||!good){if(auto* file=std::fopen(Path,"wb")){if(good)std::fwrite(data.data(),1,good,file);else std::fwrite(Magic,1,8,file);std::fclose(file);}}
        count_=out.size();return out;
    }
    // Appends from another thread: the card can take tens of milliseconds.
    void add(const SavedPipeline& p){
        if(count_>=MaxRecords||p.vertex.size()>MaxText||p.fragment.size()>MaxText)return;
        ++count_;
        const std::uint32_t h[5]{p.native,p.cubes,p.blend,std::uint32_t(p.vertex.size()),std::uint32_t(p.fragment.size())};
        std::lock_guard lock{mutex_};
        pending_.append(reinterpret_cast<const char*>(h),sizeof h);pending_+=p.vertex;pending_+=p.fragment;
        if(writing_)return;
        writing_=true;std::thread{[this]{write();}}.detach();
    }
private:
    void write(){
        sceKernelChangeThreadPriority(SCE_KERNEL_THREAD_ID_SELF,190);
        for(;;){
            sceKernelDelayThread(1000u*1000u);
            std::string part;{std::lock_guard lock{mutex_};part.swap(pending_);if(part.empty()){writing_=false;return;}}
            if(auto* file=std::fopen(Path,"ab")){std::fwrite(part.data(),1,part.size(),file);std::fclose(file);}
        }
    }
    std::mutex mutex_;std::string pending_;bool writing_{};std::size_t count_{};
};
PipelineFile& pipeline_file(){static auto* file=new PipelineFile;return *file;}   // outlives its writer thread
GLuint compile(GLenum type,const std::string& text){
    const auto shader=glCreateShader(type);require(shader!=0,"shader handle allocation");
    const char* source=text.c_str();glShaderSource(shader,1,&source,nullptr);glCompileShader(shader);
    GLint ok=0;glGetShaderiv(shader,GL_COMPILE_STATUS,&ok);
    if(!ok){char log[4096]{};glGetShaderInfoLog(shader,sizeof log,nullptr,log);sceClibPrintf("OR2 GPU shader failure: %s\n",log);
        if(auto* out=std::fopen("ux0:data/outrun2-vita/state/gpu-failed-shader.cg","w")){std::fwrite(text.data(),1,text.size(),out);std::fclose(out);}
        glDeleteShader(shader);throw std::runtime_error(std::string("Vita GPU shader: ")+log);}
    return shader;
}
#ifdef OR2_VITA_LIBPERF
// Measurement builds: state/capture.txt lists presents (decimal, one per line)
// whose finished image is saved as state/capture-N.raw, 32-bit RGBA with the
// display's stride. Reading video memory is slow: never while measuring.
// The display callback runs on a system thread with a small stack: it only
// copies the image, and the render thread writes the file at a later present.
struct Capture {unsigned long present;std::vector<std::uint8_t> image;std::atomic<bool> ready{false};};
std::list<Capture> captures;
void capture_present(void* framebuffer){
    static unsigned long presents=0;++presents;
    for(auto& c:captures)if(c.present==presents){
        std::memcpy(c.image.data(),framebuffer,c.image.size());c.ready.store(true,std::memory_order_release);
    }
}
void start_captures(){
    auto* in=std::fopen("ux0:data/outrun2-vita/state/capture.txt","r");
    if(!in)return;
    for(unsigned long n;std::fscanf(in,"%lu",&n)==1;){
        auto& c=captures.emplace_back();c.present=n;c.image.resize(std::size_t((DisplayW+63u)&~63u)*DisplayH*4u);
    }
    std::fclose(in);vglSetDisplayCallback(capture_present);
}
void write_captures(){
    for(auto& c:captures)if(c.ready.exchange(false,std::memory_order_acquire)){
        char path[96];std::snprintf(path,sizeof path,"ux0:data/outrun2-vita/state/capture-%lu.raw",c.present);
        if(auto* out=std::fopen(path,"wb")){std::fwrite(c.image.data(),1,c.image.size(),out);std::fclose(out);}
    }
}
#endif
void initialize(){
    if(initialized)return;
    // Retail sprite-format uploads need about 20 MiB in a single frame.
    // Geometry uses the separate bounded arena rather than this pool.
    vglSetCircularPoolSize(64u*1024u*1024u);
    vglSetupRenderTargetScenesNum(4,8);
    vglSetupRuntimeShaderCompiler(SHARK_OPT_FAST,SHARK_ENABLE,SHARK_ENABLE,SHARK_ENABLE);
    // This API returns whether it fell back to another resolution.
    const auto fallback=vglInitWithCustomSizes(0,DisplayW,DisplayH,64u*1024u*1024u,96u*1024u*1024u,0,0,SCE_GXM_MULTISAMPLE_NONE);
    require(!fallback,"requested display resolution unavailable");
#ifdef OR2_VITA_UNCAPPED
    // Measurement builds: present without waiting for vblank (tears).
    vglWaitVblankStart(GL_FALSE);
#endif
    check_gl("initialize");initialized=true;
#ifdef OR2_VITA_LIBPERF
    start_captures();
#endif
#ifdef OR2_VITA_GPU_UP
    sceClibPrintf("OR2 GPU: raw immediate/FVF vertices execute on GPU\n");
#endif
#ifdef OR2_VITA_GPU_INDEXED
    sceClibPrintf("OR2 GPU: vitaGL/GXM indexed vertex and pixel programs\n");
#else
    sceClibPrintf("OR2 GPU: vitaGL/GXM rasterization and pixel shaders; CPU recovered vertex programs\n");
#endif
}
GLenum compare(std::uint32_t v){require(v>=1&&v<=8,"invalid comparison");return GL_NEVER+v-1;}
GLenum blend(std::uint32_t v){
    static constexpr GLenum map[]{GL_ZERO,GL_ZERO,GL_ONE,GL_SRC_COLOR,GL_ONE_MINUS_SRC_COLOR,
        GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_DST_ALPHA,GL_ONE_MINUS_DST_ALPHA,GL_DST_COLOR,
        GL_ONE_MINUS_DST_COLOR,GL_SRC_ALPHA_SATURATE};
    if(!(v>0&&v<std::size(map)))require(false,"unsupported blend factor "+std::to_string(v));
    return map[v];
}
GLenum equation(std::uint32_t v){static constexpr GLenum map[]{GL_FUNC_ADD,GL_FUNC_ADD,GL_FUNC_SUBTRACT,GL_FUNC_REVERSE_SUBTRACT,GL_MIN,GL_MAX};require(v>0&&v<std::size(map),"unsupported blend operation");return map[v];}
GLenum stencil_op(std::uint32_t v){static constexpr GLenum map[]{GL_KEEP,GL_KEEP,GL_ZERO,GL_REPLACE,GL_INCR,GL_DECR,GL_INVERT,GL_INCR_WRAP,GL_DECR_WRAP};require(v>0&&v<std::size(map),"unsupported stencil operation");return map[v];}
void enable(GLenum state,bool on){if(on)glEnable(state);else glDisable(state);}
std::array<float,4> colour(std::uint32_t argb){return {float((argb>>16)&255)/255.f,float((argb>>8)&255)/255.f,float(argb&255)/255.f,float(argb>>24)/255.f};}

class Device final : public PcSoftD3D9Device,public HardwareScene {
public:
    std::string scene_error()const override{return errors.empty()?std::string{}:errors.front();}
    std::uint32_t presentation_target()const override{return BackBuffer;}
    Device(unsigned w,unsigned h):PcSoftD3D9Device(w,h,
#if defined(OR2_VITA_GPU_INDEXED) && defined(OR2_VITA_GPU_UP)
        RasterStorage::External
#else
        RasterStorage::Cpu
#endif
    ){
        initialize();back_w_=w;back_h_=h;gl_target_owner=nullptr;forget_gl_textures();
#ifdef OR2_VITA_WIDESCREEN
        direct_display_=(w==640u&&h==480u);
#endif
        if(!direct_display_){
            glGenTextures(1,&back_texture_);glBindTexture(GL_TEXTURE_2D,back_texture_);
            glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
#ifdef OR2_VITA_GPU_DIAGNOSTICS
            back_native_data_=vglGetTexDataPointer(GL_TEXTURE_2D);
#endif
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
            // Presentation filtering must never wrap an edge pixel to the opposite
            // side of the back buffer (visible with partially clipped particles).
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
            glGenFramebuffers(1,&back_fbo_);glBindFramebuffer(GL_FRAMEBUFFER,back_fbo_);
            glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,back_texture_,0);
            glGenRenderbuffers(1,&back_depth_);glBindRenderbuffer(GL_RENDERBUFFER,back_depth_);
            glRenderbufferStorage(GL_RENDERBUFFER,GL_DEPTH24_STENCIL8,w,h);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER,GL_DEPTH_STENCIL_ATTACHMENT,GL_RENDERBUFFER,back_depth_);
            require(glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE,"back framebuffer incomplete");
            attachments_[back_fbo_]=back_texture_;
            // Presentation reads the back texture independently of whichever
            // color attachment currently shares its logical D3D depth surface.
            glGenFramebuffers(1,&present_fbo_);glBindFramebuffer(GL_FRAMEBUFFER,present_fbo_);
            glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,back_texture_,0);
        }else{
            sceClibPrintf("OR2 GPU: native %ux%u 16:9 Hor+ direct-to-display mode (UI %ux%u+%u)\n",DisplayW,DisplayH,DisplayUiW,DisplayH,DisplayUiX);
        }
        decl_vs_cache_.reserve(32);
        glGenSamplers(6,samplers_.data());check_gl("device resources");
        glGenBuffers(1,&vertex_arena_);bind_array_buf(vertex_arena_);
        glBufferData(GL_ARRAY_BUFFER,VertexArenaBytes,nullptr,GL_DYNAMIC_DRAW);check_gl("vertex arena allocation");
    }
    ~Device()override{
        bind_vao(0);
        if(gl_fixed_owner==this)forget_gl_state();
        if(gl_target_owner==this)gl_target_owner=nullptr;
        if(gl_streams_owner==this)gl_streams_owner=nullptr;
        forget_gl_textures();forget_gl_buffers();
        glFinish();
        for(auto& e:decl_vs_cache_)if(e.vao)glDeleteVertexArrays(1,&e.vao);
        for(auto& e:up_vaos_)glDeleteVertexArrays(1,&e.name);
        for(const auto& p:programs_)glDeleteProgram(p.second);
        for(const auto& s:vs_shaders_)glDeleteShader(s.second);
        for(const auto& s:ps_shaders_)glDeleteShader(s.second);
        for(auto h:live_buffers_)if(h<buffers_gpu_.size()&&buffers_gpu_[h].valid)glDeleteBuffers(1,&buffers_gpu_[h].name);
        for(auto b:retired_buffers_)glDeleteBuffers(1,&b);
        for(auto h:live_textures_)if(h<textures_gpu_.size()&&textures_gpu_[h].valid)glDeleteTextures(textures_gpu_[h].cube?6:1,textures_gpu_[h].names.data());
        for(const auto& p:fbos_)glDeleteFramebuffers(1,&p.second);
        for(const auto& p:depths_)glDeleteRenderbuffers(1,&p.second);
        for(const auto& q:gpu_queries_)glDeleteQueries(1,&q.id);
        glDeleteSamplers(6,samplers_.data());
        if(back_fbo_)glDeleteFramebuffers(1,&back_fbo_);
        if(present_fbo_)glDeleteFramebuffers(1,&present_fbo_);
        if(back_texture_)glDeleteTextures(1,&back_texture_);
        if(back_depth_)glDeleteRenderbuffers(1,&back_depth_);
        glDeleteBuffers(1,&vertex_arena_);
    }
    void begin_gpu_frame()override{
        flush_back_clear();
        if(direct_display_){
            clear_history_.invalidate({1,BackBuffer,0});
            clear_history_.invalidate({2,DepthBuffer,0});
            clear_history_.invalidate({3,DepthBuffer,0});
        }
        refresh_program_=true;forget_gl_state();
        if(!retired_buffers_.empty()){
            glFinish();check_gl("retired buffer generations fence");
            for(auto b:retired_buffers_)glDeleteBuffers(1,&b);
            retired_buffers_.clear();forget_gl_buffers();
        }
        require(query_fence.address!=nullptr,"missing fragment completion notification");
        // Frame begin is only an opportunity to reclaim already completed
        // storage. Unsubmitted/current-scene banks retain their bytes and fence.
        arena_banks_.reclaim_completed(query_fence.value,*query_fence.address);
#ifdef OR2_VITA_GPU_DIAGNOSTICS
        if(gpu_frames_==900)begin_gxm_frame_trace();
        gxm_frame_event("logical_begin frame=%llu target=%08X depth=%08X size=%ux%u expected_back=%p",static_cast<unsigned long long>(gpu_frames_),colour_target_,depth_target_,width_,height_,back_native_data_);
#endif
        bind_target();back_clear_eligible_=true;
    }
    void finish_gpu_scene()override{}
    bool blit_gpu_frame(std::string& error)override{
        refresh_program_=true;forget_gl_state();
        try{
            require(errors.empty(),errors.empty()?"":errors.front());
            require(colour_target_==BackBuffer,"presentation target is not back buffer");
            flush_back_clear();
#ifdef OR2_VITA_GPU_DIAGNOSTICS
            gxm_frame_event("logical_present expected_back=%p source_fbo=%u",back_native_data_,present_fbo_);
#endif
            gl_target_owner=nullptr;forget_gl_textures();
            if(direct_display_){
                check_gl("presentation direct");
            }else{
                glBindFramebuffer(GL_READ_FRAMEBUFFER,present_fbo_);glBindFramebuffer(GL_DRAW_FRAMEBUFFER,0);
                glDisable(GL_SCISSOR_TEST);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
                glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);
                // Preserve the original 4:3 scene on the native 960x544 display.
                const unsigned out_w=544u*back_w_/back_h_,x=(960u-out_w)/2;
                glBlitFramebuffer(0,0,back_w_,back_h_,x,0,x+out_w,544,GL_COLOR_BUFFER_BIT,GL_LINEAR);
                check_gl("presentation blit");
            }
#ifdef OR2_VITA_UNCAPPED
            // Measurement builds: Vita3K saves the displayed frame at fixed race frames.
            if(gpu_frames_==1499||gpu_frames_==1899||gpu_frames_==2049)sceClibPrintf("VITA3K_SCREENSHOT or2-frame-%llu\n",static_cast<unsigned long long>(gpu_frames_+1));
#endif
            ++gpu_frames_;
#ifdef OR2_VITA_LIBPERF
            write_captures();
            if(gpu_frames_%300==0){
                {
                    char text[160];std::snprintf(text,sizeof text,"GPU_ALPHA frame=%llu elided=%llu kept=%llu pipelines=%u\n",
                        static_cast<unsigned long long>(gpu_frames_),static_cast<unsigned long long>(alpha_elided_),
                        static_cast<unsigned long long>(alpha_kept_),unsigned(programs_.size()));
                    perf::log("render_thread.txt",text);
                }
                alpha_elided_=alpha_kept_=0;
            }
#endif
#if defined(OR2_VITA_GPU_DIAGNOSTICS) || defined(OR2_VITA_UNCAPPED)
            if(gpu_frames_%60==0)sceClibPrintf("OR2 GPU frame=%llu draws=%llu triangles=%llu pipelines=%u cpu_pixels=%llu scratch_peak=%u arena_wraps=%u\n",
                static_cast<unsigned long long>(gpu_frames_),static_cast<unsigned long long>(gpu_draws_),
                static_cast<unsigned long long>(triangles_drawn),unsigned(programs_.size()),static_cast<unsigned long long>(pixels_shaded),vglGetCircularPoolPeak(),vertex_arena_wraps_);
            if(gpu_frames_%60==0)sceClibPrintf("OR2 GPU CACHE queries=%llu float_writes=%llu float_reuses=%llu unit_writes=%llu sampler_writes=%llu sampler_reuses=%llu\n",(unsigned long long)uniform_queries_,(unsigned long long)uniform_writes_,(unsigned long long)uniform_reuses_,(unsigned long long)unit_writes_,(unsigned long long)param_writes_,(unsigned long long)param_reuses_);
            if(gpu_frames_%60==0)sceClibPrintf("OR2 GPU SUBMIT program_binds=%llu program_reuses=%llu default_attributes=%llu index_hits=%llu indices_scanned=%llu\n",(unsigned long long)program_binds_,(unsigned long long)program_reuses_,(unsigned long long)default_attribute_writes_,(unsigned long long)index_ranges_.hits(),(unsigned long long)index_ranges_.scanned_indices());
            if(gpu_frames_%60==0)sceClibPrintf("OR2 GPU CLEARS performed=%llu skipped=%llu planes_skipped=%llu back_deferred=%llu\n",(unsigned long long)clear_commands_,(unsigned long long)clear_commands_skipped_,(unsigned long long)clear_planes_skipped_,(unsigned long long)deferred_back_clears_);
            if(gpu_frames_%60==0)sceClibPrintf("OR2 GPU ARENA bank_reuses=%llu fallback_finishes=%u\n",(unsigned long long)arena_bank_reuses_,vertex_arena_wraps_);
#endif
            return true;
        }catch(const std::exception& e){error=e.what();return false;}
    }
    bool blit_gpu_rgba(const RgbaFrame& frame,std::string& error)override{
        refresh_program_=true;forget_gl_state();
        // Movies are decoded on CPU; upload them to a GPU texture, never run
        // a software rasterizer as a fallback for a missing GPU operation.
        try{
            flush_back_clear();
            require(valid_frame(frame)&&frame.pitch==std::size_t(frame.width)*4,"movie frame layout");
            gl_target_owner=nullptr;forget_gl_textures();
            GLuint tex=0,fbo=0;glGenTextures(1,&tex);glBindTexture(GL_TEXTURE_2D,tex);
            glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,frame.width,frame.height,0,GL_RGBA,GL_UNSIGNED_BYTE,frame.data);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
            glGenFramebuffers(1,&fbo);glBindFramebuffer(GL_FRAMEBUFFER,fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,tex,0);
            require(glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE,"movie framebuffer incomplete");
            glBindFramebuffer(GL_READ_FRAMEBUFFER,fbo);glBindFramebuffer(GL_DRAW_FRAMEBUFFER,0);
            glDisable(GL_SCISSOR_TEST);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);
            const unsigned w=std::min(DisplayW,DisplayH*frame.width/frame.height),h=std::min(DisplayH,DisplayW*frame.height/frame.width),x=(DisplayW-w)/2,y=(DisplayH-h)/2;
            glBlitFramebuffer(0,frame.height,frame.width,0,x,y,x+w,y+h,GL_COLOR_BUFFER_BIT,GL_LINEAR);
            glDeleteFramebuffers(1,&fbo);glDeleteTextures(1,&tex);check_gl("movie blit");return true;
        }catch(const std::exception& e){error=e.what();return false;}
    }
    std::uint32_t create_texture_from_file(const PcTextureFileRequest& q)override{
        Object o;o.kind=5;std::string error;
        require(pc_d3dx_texture_from_file(q,o.texture,error),error);
        o.rgba.resize(o.texture.faces.size());
        for(unsigned f=0;f<o.texture.faces.size();++f)o.rgba[f].resize(o.texture.faces[f].size());
        const auto h=store_object(std::move(o));
#ifdef OR2_VITA_GPU_DIAGNOSTICS
        sceIoMkdir("ux0:data/outrun2-vita/state/gpu-inputs",0777);
        char path[128];std::snprintf(path,sizeof path,"ux0:data/outrun2-vita/state/gpu-inputs/%u.dds",h);
        if(auto* out=std::fopen(path,"wb")){std::fwrite(q.data,1,q.size,out);std::fclose(out);}
#endif
        upload(h);return h;
    }
    std::uint32_t create_texture(std::uint32_t w,std::uint32_t h,std::uint32_t levels,std::uint32_t,std::uint32_t format,std::uint32_t)override{return empty(false,w,h,levels,format);}
    std::uint32_t create_cube_texture(std::uint32_t edge,std::uint32_t levels,std::uint32_t,std::uint32_t format,std::uint32_t)override{return empty(true,edge,edge,levels,format);}
    std::uint32_t create_depth_stencil_surface(std::uint32_t w,std::uint32_t h,std::uint32_t format,std::uint32_t msaa,std::uint32_t,std::uint32_t)override{
        require(w&&h&&!msaa&&format==75,"unsupported depth surface format or MSAA");
        Object o;o.kind=6;o.width=w;o.height=h;o.format=format;return store_object(std::move(o));
    }
    void set_render_target(std::uint32_t index,std::uint32_t h)override{
#ifdef OR2_VITA_GPU_DIAGNOSTICS
        gxm_frame_event("logical_target index=%u old=%08X new=%08X",index,colour_target_,h);
#endif
        require(index==0&&h!=0,"invalid render target");
        if(h!=BackBuffer){const auto* o=object(h);require(o&&o->kind==6&&o->parent,"render target is not texture surface");}
        if(h!=colour_target_){refresh_program_=true;forget_gl_state();contents_forgotten_=false;add_ref(h);const auto old=colour_target_;colour_target_=h;release(old);++render_target_switches;}
        if(h==BackBuffer){width_=back_w_;height_=back_h_;}else{width_=object(h)->width;height_=object(h)->height;}
        // Hybrid builds still need the decoder's CPU scratch dimensions.
        // Full GPU geometry owns no CPU framebuffer. Actual attachment
        // compatibility is always checked in bind_target().
        if(cpu_raster_storage()){
            depth_.resize(std::size_t(width_)*height_);stencil_.resize(depth_.size());
        }
        soft_viewport_={0,0,float(width_),float(height_),0,1};fixed_dirty_mask_|=FixViewport;clip_fix_dirty_=true;
    }
    void set_render_state(std::uint32_t s,std::uint32_t v)override{
        if(s<render.size()&&render[s]!=v){
            PcSoftD3D9Device::set_render_state(s,v);
            switch(s){
            case RS_FILLMODE:case RS_SCISSORTESTENABLE:
                fixed_dirty_mask_|=FixViewport;break;
            case RS_ZENABLE:case RS_ZWRITEENABLE:case RS_ZFUNC:
                fixed_dirty_mask_|=FixDepth;dip_dirty_=true;break;
            case RS_CULLMODE:
                fixed_dirty_mask_|=FixCull;dip_dirty_=true;break;
            case RS_ALPHABLENDENABLE:case RS_SRCBLEND:case RS_DESTBLEND:case RS_BLENDOP:
            case RS_SEPARATEALPHABLENDENABLE:case RS_SRCBLENDALPHA:case RS_DESTBLENDALPHA:case RS_BLENDOPALPHA:
                fixed_dirty_mask_|=FixBlend;prog_dirty_=true;blend_key_dirty_=true;dip_dirty_=true;break;
            case RS_COLORWRITEENABLE:
                fixed_dirty_mask_|=FixColor;prog_dirty_=true;blend_key_dirty_=true;dip_dirty_=true;break;
            case RS_STENCILENABLE:case 53:case 54:case 55:case 56:case 57:case 58:case 59:
                fixed_dirty_mask_|=FixStencil;dip_dirty_=true;break;
            case RS_SLOPESCALEDEPTHBIAS:case RS_DEPTHBIAS:
                fixed_dirty_mask_|=FixOffset;break;
            case RS_ALPHATESTENABLE:case RS_ALPHAFUNC:case RS_ALPHAREF:
                prog_dirty_=true;dirty_ps_u(AlphaTest);dip_dirty_=true;break;
            case RS_FOGENABLE:case RS_FOGTABLEMODE:
                prog_dirty_=true;dirty_ps_u(FogParams);break;
            case RS_FOGCOLOR:case RS_FOGSTART:
                dirty_ps_u(FogColour);break;
            case RS_FOGDENSITY:case RS_FOGEND:
                dirty_ps_u(FogParams);break;
            case RS_TEXTUREFACTOR:
                dirty_ps_u(TextureFactor);break;
            case RS_SPECULARENABLE:
                if(!pixel_shader)prog_dirty_=true;break;
            default:break;
            }
        }
    }
    inline void fast_rebind(std::uint32_t& slot,std::uint32_t h){
        const auto old=slot;if(old==h)return;
        if(auto* n=object(h))++n->refs;
        slot=h;
        if(auto* o=object(old)){
            if(o->refs>1)--o->refs;
            else release(old);
        }
    }
    void set_viewport(const std::uint32_t v[6])override{fixed_dirty_mask_|=FixViewport;clip_fix_dirty_=true;PcSoftD3D9Device::set_viewport(v);}
    void set_pixel_shader(std::uint32_t ps)override{if(ps!=pixel_shader){prog_dirty_=true;fast_rebind(pixel_shader,ps);}}
    void set_fvf(std::uint32_t v)override{if(v!=fvf())prog_dirty_=true;PcSoftD3D9Device::set_fvf(v);}
    void set_texture(std::uint32_t s,std::uint32_t t)override{
        if(s>=textures.size()||textures[s]==t)return;
        if(s<6u){
            const auto old_h=textures[s];
            tex_dirty_mask_|=std::uint8_t(1u<<s);
            auto tex_sig=[&](std::uint32_t h)->std::uint32_t{
                if(!h)return 0u;
                if(h<textures_gpu_.size()&&textures_gpu_[h].valid)
                    return (textures_gpu_[h].cube?2u:1u)|(std::uint32_t(textures_gpu_[h].min_alpha)<<8);
                return 0xffffffffu; // not uploaded yet: force program check
            };
            const auto s_old=tex_sig(old_h),s_new=tex_sig(t);
            if((s_old&0xffu)!=(s_new&0xffu)||s_new==0xffffffffu)prog_dirty_=true;
            else if(s_old!=s_new)tex_alpha_dirty_=true;
        }
        fast_rebind(textures[s],t);
    }
    void set_sampler_state(std::uint32_t s,std::uint32_t t,std::uint32_t v)override{
        if(s<sampler.size()&&t<sampler[s].size()&&sampler[s][t]!=v){
            sampler[s][t]=v;
            if(s<6u){tex_dirty_mask_|=std::uint8_t(1u<<s);cached_samplers_[s].valid=false;}
        }
    }
    void set_texture_stage_state(std::uint32_t s,std::uint32_t t,std::uint32_t v)override{
        if(s<stage.size()&&t<stage[s].size()&&stage[s][t]!=v){
            stage[s][t]=v;
            if(s<4u&&!pixel_shader)prog_dirty_=true;
            if(t>=7u&&t<=10u)dirty_ps_u(Bump);
            else if(t==22u||t==23u)dirty_ps_u(Luminance);
            else if(t==32u)dirty_ps_u(Konst);
        }
    }
    void set_pixel_shader_constant_f(std::uint32_t s,const float* v,std::uint32_t n)override{
        if(!v||!n||s>=ps_constants.size())return;
        const auto count=std::min<std::uint32_t>(n,std::uint32_t(ps_constants.size()-s));
        const std::size_t bytes=std::size_t(count)*16u;
        if(std::memcmp(ps_constants[s].data(),v,bytes)==0)return;
        std::memcpy(ps_constants[s].data(),v,bytes);
        dirty_ps_u(PixelConstants);
    }
    void set_vertex_shader_constant_f(std::uint32_t s,const float* v,std::uint32_t n)override{
        if(!v||!n||s>=vs_constants.size())return;
        const auto count=std::min<std::uint32_t>(n,std::uint32_t(vs_constants.size()-s));
        const std::size_t bytes=std::size_t(count)*16u;
        if(count==1u&&std::memcmp(vs_constants[s].data(),v,16u)==0)return;
#ifndef __vita__
        if(count>1u&&std::memcmp(vs_constants[s].data(),v,bytes)==0)return;
#endif
        const float old_c0w=vs_constants[0][3];
        std::memcpy(vs_constants[s].data(),v,bytes);
        vs_dirty_lo=std::min(vs_dirty_lo,s);
        vs_dirty_hi=std::max(vs_dirty_hi,s+count);
        const auto gen=++vs_const_gen_;
        if(__builtin_expect(gen==0u,0)){vs_const_gen_=1u;vs_reg_gen_.fill(0);for(auto& u:uniforms_)u.vc_gen=0;}
        for(std::uint32_t r=s,e=s+count;r<e;++r){vs_dirty_bits_[r>>6]|=1ull<<(r&63u);vs_reg_gen_[r]=vs_const_gen_;}
        if(s<28u){
            if(s==0u&&vs_constants[0][3]!=old_c0w)vs_alpha_c0_dirty_=true;
            if(s+count>10u)vs_alpha_dirty_=true;
        }
    }
    // Indexed draws rebind their vertex arrays and index buffer only after one
    // of these changed (or a buffer was written or released).
    void set_stream_source(std::uint32_t s,std::uint32_t b,std::uint32_t o,std::uint32_t st)override{
        if(s>=streams.size())return;
        auto& dst=streams[s];
        if(dst.buffer==b&&dst.offset==o&&dst.stride==st)return;
        streams_dirty_=true;
        fast_rebind(dst.buffer,b);dst.offset=o;dst.stride=st;
    }
    void set_vertex_declaration(std::uint32_t d)override{if(d!=declaration){streams_dirty_=true;fast_rebind(declaration,d);}}
    void set_vertex_shader(std::uint32_t v)override{if(v!=vertex_shader){streams_dirty_=true;fast_rebind(vertex_shader,v);}}
    void set_indices(std::uint32_t b)override{if(b!=indices){indices_dirty_=true;fast_rebind(indices,b);}}
    void set_depth_stencil_surface(std::uint32_t h)override{
#ifdef OR2_VITA_GPU_DIAGNOSTICS
        gxm_frame_event("logical_depth old=%08X new=%08X",depth_target_,h);
#endif
        if(h!=0&&h!=DepthBuffer){const auto* o=object(h);require(o&&o->kind==6&&!o->parent,"invalid depth surface");}
        if(h!=depth_target_){refresh_program_=true;forget_gl_state();contents_forgotten_=false;add_ref(h);const auto old=depth_target_;depth_target_=h;release(old);}
    }
    void clear(std::uint32_t flags,std::uint32_t c,float z,std::uint32_t s)override{
        OR2_VITA_PERF(DeviceClear);
        refresh_program_=true;forget_gl_state();
        checked([&]{
#ifdef OR2_VITA_GPU_DIAGNOSTICS
        gxm_frame_event("logical_clear target=%08X depth=%08X flags=%u color=%08X z=%.9g stencil=%u",colour_target_,depth_target_,flags,c,double(z),s);
#endif
        require(!(flags&~7u),"unsupported clear flags");
        // Keep the first back/default-depth clear until these owned planes are
        // consumed. Reflection/shadow work on independent storage can go first.
        if(flags&&std::isfinite(z)&&z>=0&&z<=1&&!active_gpu_query_&&back_clear_eligible_&&colour_target_==BackBuffer&&depth_target_==DepthBuffer){
            validate_clear_target();
            pending_back_clear_={true,flags,c,s,z};back_clear_eligible_=false;++deferred_back_clears_;return;
        }
        if(touches_default_storage())flush_back_clear();
        clear_now(flags,c,z,s);
        });
    }
    void unlock_rect(std::uint32_t h)override{
        auto* o=object(h);require(o&&o->parent,"invalid texture unlock");auto* parent=object(o->parent);require(parent,"missing texture parent");
        ensure_surface_scratch(*o);
        clear_history_.invalidate_resource(1,o->parent);
        auto& pixels=parent->rgba[o->face][o->level];pixels.resize(std::size_t(o->width)*o->height*4);
        PcSoftD3D9Device::unlock_rect(h);
        auto& t=upload(o->parent);t.min_alpha=0;prog_dirty_=true;tex_dirty_mask_=0x3fu;forget_gl_textures();glBindTexture(t.target,t.name);
        glBindTexture(GL_TEXTURE_2D,t.names[o->face]);
        glTexSubImage2D(GL_TEXTURE_2D,o->level,0,0,o->width,o->height,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
        std::vector<std::uint8_t>().swap(pixels);check_gl("texture unlock");
    }
    std::uint8_t* lock(std::uint32_t h,std::uint32_t offset,std::uint32_t size,std::uint32_t flags)override{
        auto* p=PcSoftD3D9Device::lock(h,offset,size,flags);
        if(p){
            streams_dirty_=indices_dirty_=true;
            index_ranges_.invalidate(h);
            if(h<buffers_gpu_.size()&&buffers_gpu_[h].valid){
                const GLuint old=buffers_gpu_[h].name;
                for(auto& e:decl_vs_cache_){for(auto& v:e.bound_vbo)if(v==old)v=0;if(e.bound_ebo==old)e.bound_ebo=0;}
            }
            if(h>=buffer_versions_.size())buffer_versions_.resize(std::size_t(h)+1,0);
            auto& version=buffer_versions_[h];require(version!=UINT64_MAX,"buffer generation exhausted");++version;
        }
        return p;
    }
    void release(std::uint32_t h)override{
        const auto* before=object(h);
        if(!before)return;
        const auto parent=before->parent;
        const auto kind=before->kind;
        PcSoftD3D9Device::release(h);
        // A surviving reference changes no storage or parent ownership. Final
        // and invalid releases still perform the complete resource cleanup.
        if(object(h))return;
        streams_dirty_=indices_dirty_=true;prog_dirty_=true;tex_dirty_mask_=0x3fu;gl_target_owner=nullptr;contents_forgotten_=false;
        clear_history_.invalidate_resource(1,h);clear_history_.invalidate_resource(2,h);clear_history_.invalidate_resource(3,h);
        if(parent&&!object(parent))clear_history_.invalidate_resource(1,parent);
        if(kind==1){
            if(h<buffers_gpu_.size()&&buffers_gpu_[h].valid){
                const GLuint dead=buffers_gpu_[h].name;
                for(auto& e:decl_vs_cache_){for(auto& v:e.bound_vbo)if(v==dead)v=0;if(e.bound_ebo==dead)e.bound_ebo=0;}
                retired_buffers_.push_back(dead);buffers_gpu_[h]=GpuBuffer{};
            }
            if(h<buffer_versions_.size())buffer_versions_[h]=0;
            index_ranges_.invalidate(h);
            bound_stream_vbo_.fill(0);
        }
        if(kind==2||kind==3){
            if(kind==2&&h==cached_decl_)cached_decl_=0;
            if(kind==3&&h==cached_vs_)cached_vs_=0;
            auto match=[kind,h](const DeclVsCacheEntry& e){return kind==2?(e.decl==h):(e.vs==h);};
            for(auto& e:decl_vs_cache_)if(match(e)&&e.vao){if(gl_current_vao==e.vao)bind_vao(0);glDeleteVertexArrays(1,&e.vao);e.vao=0;}
            decl_vs_cache_.erase(std::remove_if(decl_vs_cache_.begin(),decl_vs_cache_.end(),match),decl_vs_cache_.end());
            active_decl_vs_idx_=-1;
        }
        // Objects are destroyed only by release(); a parent destroyed by this
        // call runs this override itself (nested virtual release). Only h's
        // GPU objects can be new garbage: look them up instead of sweeping
        // every texture, which cost ~8% of the render thread.
        if(kind==5&&h<textures_gpu_.size()&&textures_gpu_[h].valid){
            glDeleteTextures(textures_gpu_[h].cube?6:1,textures_gpu_[h].names.data());textures_gpu_[h]=Texture{};forget_gl_textures();}
        if(kind==4&&h<pixel_meta_.size())pixel_meta_[h]=PixelMeta{};
        if(kind==6){
            for(auto i=fbos_.begin();i!=fbos_.end();){const auto depth=std::uint32_t(i->first>>32);
                if(depth&&!object(depth)){attachments_.erase(i->second);glDeleteFramebuffers(1,&i->second);i=fbos_.erase(i);}else ++i;}
            if(const auto depth=depths_.find(h);depth!=depths_.end()){glDeleteRenderbuffers(1,&depth->second);depths_.erase(depth);}
        }
    }
    std::uint32_t draw_indexed_primitive(std::uint32_t type,std::int32_t base,std::uint32_t min,std::uint32_t vertices,std::uint32_t start,std::uint32_t count)override{
#ifdef OR2_VITA_GPU_INDEXED
        (void)min;(void)vertices;
        OR2_VITA_PERF_FULL(DeviceIndexed);
        return checked([&]{return indexed_gpu(type,base,start,count);});
#else
        return checked([&]{batch_.clear();const auto rc=PcSoftD3D9Device::draw_indexed_primitive(type,base,min,vertices,start,count);require(rc==0,errors.empty()?"vertex decoding failed: type="+std::to_string(type)+" count="+std::to_string(count)+" indices="+std::to_string(indices)+" declaration="+std::to_string(declaration)+" vs="+std::to_string(vertex_shader):errors.front());flush();return rc;});
#endif
    }
    void draw_primitive_up(std::uint32_t type,std::uint32_t count,const void* data,std::uint32_t stride)override{
        checked([&]{
        OR2_VITA_PERF_FULL(DeviceUp);
        if(!(type==1||type==4||type==5||type==6))require(false,"unsupported immediate primitive "+std::to_string(type));
#ifdef OR2_VITA_GPU_UP
        if(type==1){points_gpu(count,data,stride);return;}
        immediate_gpu(type,count,data,stride);
#else
        batch_.clear();PcSoftD3D9Device::draw_primitive_up(type,count,data,stride);flush();
#endif
        });
    }
    std::uint32_t create_occlusion_query()override{
        return checked([&]{
            require(gpu_queries_.size()<128,"native query pool exhausted");
            GpuQuery q;glGenQueries(1,&q.id);require(q.id!=0,"native query allocation");check_gl("query allocation");
            gpu_queries_.push_back(q);return QueryBase+std::uint32_t(gpu_queries_.size()-1);
        });
    }
    void query_issue(std::uint32_t h,std::uint32_t flags)override{
        flush_back_clear();
        refresh_program_=true;forget_gl_state();
        checked([&]{
            require(h>=QueryBase&&h-QueryBase<gpu_queries_.size(),"invalid query handle");
            auto& q=gpu_queries_[h-QueryBase];
            require(flags==1||flags==2,"unsupported query flags");
            if(flags==2){
                require(active_gpu_query_==0,"overlapping occlusion queries are not implemented");
                // Never reset a native counter while the preceding GPU write
                // is pending; the next completed result is allowed to block.
                if(q.issued){GLuint previous=0;glGetQueryObjectuiv(q.id,GL_QUERY_RESULT,&previous);}
                bind_target();glBeginQuery(GL_SAMPLES_PASSED,q.id);active_gpu_query_=h;q.issued=false;
            }else{
                require(active_gpu_query_==h,"ending an inactive occlusion query");
                glEndQuery(GL_SAMPLES_PASSED);active_gpu_query_=0;q.issued=true;
            }
            check_gl("query issue");
        });
    }
    std::uint32_t query_get_data(std::uint32_t h,std::uint32_t& samples)override{
        return checked([&]{
            samples=0;require(h>=QueryBase&&h-QueryBase<gpu_queries_.size(),"invalid query handle");
            const auto& q=gpu_queries_[h-QueryBase];if(active_gpu_query_==h)return 1u;
            if(!q.issued)return 0u;
            GLuint ready=0;glGetQueryObjectuiv(q.id,GL_QUERY_RESULT_AVAILABLE,&ready);check_gl("query readiness");if(!ready)return 1u;
            GLuint result=0;glGetQueryObjectuiv(q.id,GL_QUERY_RESULT,&result);samples=result;check_gl("query result");return 0u;
        });
    }
private:
    // Six ordinary GPU textures implement a cube. This retains authored mip
    // levels and renderable faces, unsupported by this vitaGL's native cubes.
    struct Texture {GLuint name{};GLenum target{GL_TEXTURE_2D};std::array<GLuint,6> names{};bool cube{};bool valid{};std::uint8_t min_alpha{0},levels{1};
        std::array<GLint,4> tex_params{};bool tex_params_valid{};
#ifdef OR2_VITA_GPU_DIAGNOSTICS
        unsigned bytes{},hash{};
#endif
    };
    unsigned back_w_{},back_h_{};bool direct_display_{false};GLuint back_texture_{},back_fbo_{},present_fbo_{},back_depth_{};
    std::array<GLuint,6> samplers_{};
    std::vector<Texture> textures_gpu_;
    std::vector<std::uint32_t> live_textures_;
    // Pinned vitaGL stores depth/stencil per FBO, not in its renderbuffer
    // objects. One FBO per logical D3D depth surface preserves sharing across
    // different color targets; no-depth targets can share by dimensions.
    std::map<std::uint64_t,GLuint> fbos_;
    std::map<GLuint,GLuint> attachments_;
    std::map<std::uint32_t,GLuint> depths_;
    std::map<std::string,GLuint> programs_;
    std::map<std::string,GLuint> vs_shaders_,ps_shaders_;
    enum UniformSlot : unsigned {PixelConstants,TextureFactor,Bump,Luminance,Konst,FogColour,FogParams,AlphaTest,VertexConstants,ClipFix,Viewport,Wvp,WorldView,PointParams,PointScale,UniformCount};
    struct ProgramUniforms {
        std::array<GLint,UniformCount> locations{};
        std::array<GpuUniformSnapshot,UniformCount> values;
        std::array<std::array<GLint,6>,6> textures{};
        std::array<std::array<GpuParameterSnapshot<GLint>,6>,6> units;
        std::array<std::uint32_t,8> ps_u_gen{};
        std::uint32_t vc_gen{};
        std::array<std::int8_t,6> stage_unit_base{};
        std::uint8_t active_stages{};
    };
    std::vector<ProgramUniforms> uniforms_;
    // These sampler objects are private to this Device. Clear/blit/target
    // operations never write their parameters or any linked-program uniform.
    std::array<std::array<GpuParameterSnapshot<GLint>,4>,6> sampler_params_;
    std::uint64_t uniform_queries_{},uniform_writes_{},uniform_reuses_{},unit_writes_{},param_writes_{},param_reuses_{};
    using ProgramKey=std::array<std::uint32_t,60>;
    using FastProgKey=std::array<std::uint32_t,15>;
    struct FastProgSlot { FastProgKey key{}; GLuint prog{}; };
    static constexpr std::size_t FastProgSlots=512;
    std::array<FastProgSlot,FastProgSlots> fast_progs_{};
    FastProgKey last_fast_key_{};GLuint last_fast_prog_{};
    std::map<ProgramKey,GLuint> program_keys_;
    ProgramKey last_program_key_{};GLuint last_program_{};
    std::vector<Vertex> batch_;bool batch_rhw_{};
    // Only the first constants().size() rows are written and uploaded per draw.
    std::array<std::array<float,4>,256> packed_constants_;
    struct GpuBuffer {GLuint name{};std::uint64_t version{};std::size_t byte_size{};const std::uint8_t* data_ptr{};std::uint32_t alpha_key{};std::uint8_t min_alpha{0};bool valid{};unsigned last_ir_start{},last_ir_count{},last_ir_high{};};
    std::vector<GpuBuffer> buffers_gpu_;
    std::vector<std::uint32_t> live_buffers_;
    std::vector<std::uint64_t> buffer_versions_;
    std::uint64_t buffer_version(unsigned h)const{return h<buffer_versions_.size()?buffer_versions_[h]:0ull;}
    struct PixelMeta {
        bool valid{};bool alpha_known{};bool alpha_d0{};bool alpha_one_minus_sq{};std::uint8_t alpha_tex_mask{};
        std::uint8_t used_tex_mask{0xff};
    };
    std::vector<PixelMeta> pixel_meta_;
    std::uint8_t stream_v5_min_alpha_{255};
    std::uint64_t alpha_elided_{},alpha_kept_{};
    enum FixedBits : std::uint8_t { FixViewport=1u<<0,FixDepth=1u<<1,FixCull=1u<<2,FixBlend=1u<<3,FixColor=1u<<4,FixStencil=1u<<5,FixOffset=1u<<6,FixAll=0x7fu };
    struct CachedSampler { GLint wrap_u{},wrap_v{},mag{},min_single{},min_mip{}; bool valid{}; };
    std::array<CachedSampler,6> cached_samplers_{};
    std::uint8_t fixed_dirty_mask_{FixAll};bool last_fixed_rhw_{false},last_fixed_ui_rect_{false};
    bool prog_dirty_{true},blend_key_dirty_{true},tex_alpha_dirty_{true},vs_alpha_dirty_{true},vs_alpha_c0_dirty_{true},clip_fix_dirty_{true},dip_dirty_{true};
    std::uint32_t cached_blend_key_{0};
    GLuint last_indexed_prog_{0},last_tex_prog_{0},last_ps_u_prog_{0},last_clip_prog_{0};
    std::uint8_t tex_dirty_mask_{0x3fu};
    unsigned ps_u_dirty_{~0u};
    std::array<std::uint32_t,8> ps_u_gen_{1,1,1,1,1,1,1,1};
    inline void dirty_ps_u(UniformSlot s){
        ps_u_dirty_|=1u<<s;
        if(__builtin_expect(++ps_u_gen_[s]==0u,0)){ps_u_gen_[s]=1u;for(auto& u:uniforms_)u.ps_u_gen[s]=0;}
    }
    std::uint32_t vs_const_gen_{1};GLuint last_vc_program_{0};
    std::uint64_t vs_dirty_bits_[4]{~0ull,~0ull,~0ull,~0ull};
    std::array<std::uint32_t,256> vs_reg_gen_{};
    struct UpLayoutCacheEntry { unsigned fvf{},stride{}; bool points{}; GpuUpLayout layout; };
    std::vector<UpLayoutCacheEntry> up_layout_cache_;
    const GpuUpLayout& lookup_up_layout(unsigned fvf_val,unsigned stride_val,bool points){
        for(const auto& e:up_layout_cache_)if(e.fvf==fvf_val&&e.stride==stride_val&&e.points==points)return e.layout;
        auto layout=gpu_up_layout(fvf_val,stride_val);
        if(points){layout.fields.push_back({0,16,1,0,5,0});layout.bytes=24;}
        up_layout_cache_.push_back({fvf_val,stride_val,points,std::move(layout)});
        return up_layout_cache_.back().layout;
    }
    struct UpFixedCacheEntry { unsigned fvf{}; const GpuVertexProgram* prog{}; };
    std::vector<UpFixedCacheEntry> up_fixed_fast_;
    const GpuVertexProgram* lookup_up_fixed(unsigned fvf_val){
        for(const auto& e:up_fixed_fast_)if(e.fvf==fvf_val)return e.prog;
        auto it=up_fixed_programs_.find(fvf_val);
        if(it==up_fixed_programs_.end())it=up_fixed_programs_.emplace(fvf_val,gpu_up_fixed_program(fvf_val)).first;
        up_fixed_fast_.push_back({fvf_val,&it->second});
        return &it->second;
    }
    GpuIndexRangeCache index_ranges_;
    std::vector<GLuint> retired_buffers_;
    struct VsProgCacheEntry { unsigned vs{},bgra{}; const GpuVertexProgram* prog{}; };
    std::vector<VsProgCacheEntry> vs_prog_fast_;
    std::map<std::pair<unsigned,unsigned>,GpuVertexProgram> vertex_programs_;
    const GpuVertexProgram* lookup_vertex_program(unsigned vs_handle,const PcShaderProgram& vs_prog,unsigned bgra){
        for(const auto& e:vs_prog_fast_)if(e.vs==vs_handle&&e.bgra==bgra)return e.prog;
        const auto key=std::make_pair(vs_handle,bgra);
        auto it=vertex_programs_.find(key);
        if(it==vertex_programs_.end())it=vertex_programs_.emplace(key,gpu_vertex_program(vs_prog,bgra)).first;
        vs_prog_fast_.push_back({vs_handle,bgra,&it->second});
        return &it->second;
    }
    const GpuVertexProgram* active_vertex_{};
    bool native_vertices_{};unsigned native_bgra_{},native_up_fvf_{};
    std::map<unsigned,GpuVertexProgram> up_fixed_programs_;
    GpuVertexProgram point_program_=gpu_point_program();
    bool native_points_{};GpuPointConfig point_config_{};
    std::uint64_t gpu_up_draws_{},gpu_up_bytes_{};
    std::uint64_t gpu_indexed_draws_{},gpu_buffer_uploads_{},gpu_buffer_bytes_{};

    static constexpr std::size_t VertexArenaBytes=GpuArenaBanks::ArenaBytes;
    GLuint vertex_arena_{};GpuArenaBanks arena_banks_;
    unsigned vertex_arena_wraps_{};
    std::uint64_t arena_bank_reuses_{};
    std::array<std::size_t,2> arena_bank_high_{};
    unsigned diagnostic_draws_{},diagnostic_sprites_{};
#ifdef OR2_VITA_GPU_DIAGNOSTICS
    void* back_native_data_{};
#endif
    std::uint64_t gpu_frames_{},gpu_draws_{};
    bool reported_nan_lod_{};
    bool refresh_program_{true};
    struct TargetKey {std::uint32_t colour{},depth{};unsigned w{},h{};
        bool operator==(const TargetKey& o)const{return colour==o.colour&&depth==o.depth&&w==o.w&&h==o.h;}} bound_target_;
    bool contents_forgotten_{};
    // Indexed draw bindings kept while the streams, declaration, vertex shader
    // and buffer contents stay as they were (streams_dirty_ / indices_dirty_).
    bool streams_dirty_{true},indices_dirty_{true};
    std::uint64_t stream_vertex_limit_{};      // largest vertex index every bound stream holds
    std::array<std::size_t,4> stream_bound_rem_{};
    std::array<std::uint32_t,4> stream_bound_stride_{};
    bool stream_bounds_fast_{false};
    const GpuVertexProgram* stream_vertex_{};unsigned stream_bgra_{};
    struct ResolvedAttr { unsigned reg,stream,offset; GLint gl_size; GLenum gl_type; GLboolean gl_norm; };
    struct DeclVsCacheEntry {
        std::uint32_t decl{},vs{};
        std::array<std::uint32_t,4> stream_off{},stream_stride{},stream_max_end{};
        std::array<ResolvedAttr,16> resolved{};
        unsigned nresolved{},bgra{},bound_inputs{},v5_stream{},v5_off{},v5_stride{},v5_type{};
        std::uint8_t stream_mask{};
        bool v5_bound{};
        const GpuVertexProgram* sv{};
        GLuint vao{0};
        bool vao_ready{false};
        std::array<GLuint,4> bound_vbo{};
        GLuint bound_ebo{0};
    };
    std::vector<DeclVsCacheEntry> decl_vs_cache_;
    int active_decl_vs_idx_{-1};
    std::array<std::uint8_t,64> decl_vs_hint_{}; // Where the entry of a declaration/shader pair was last found.
    // One vertex array object per immediate layout and vertex program, over the
    // arena: consecutive draws alternate layouts, and describing them again in
    // a shared object makes vitaGL patch the vertex program for every change.
    struct UpVao { unsigned fvf{},stride{};bool points{};const GpuVertexProgram* prog{};GLuint name{}; };
    std::vector<UpVao> up_vaos_;
    std::uint32_t cached_decl_{0},cached_vs_{0};
    std::array<std::uint32_t,4> cached_stream_off_{},cached_stream_stride_{},cached_stream_max_end_{};
    std::array<ResolvedAttr,16> cached_resolved_{};
    unsigned cached_nresolved_{0},cached_bgra_{0},cached_bound_inputs_{0},cached_v5_stream_{0},cached_v5_off_{0},cached_v5_stride_{0},cached_v5_type_{0};
    std::uint8_t cached_stream_mask_{0};
    bool cached_v5_bound_{false};
    const GpuVertexProgram* cached_sv_{nullptr};
    std::array<GLuint,4> bound_stream_vbo_{};
    GpuClearHistory clear_history_;
    struct PendingBackClear {bool active{};unsigned flags{},colour{},stencil{};float depth{};} pending_back_clear_;
    bool back_clear_eligible_{},flushing_back_clear_{};
    std::uint64_t deferred_back_clears_{},clear_commands_{},clear_commands_skipped_{},clear_planes_skipped_{};
    bool touches_default_storage()const{return colour_target_==BackBuffer||depth_target_==DepthBuffer;}
    GpuClearHistory::Key colour_clear_key(){
        if(colour_target_==BackBuffer)return {1,BackBuffer,0};
        const auto* surface=object(colour_target_);require(surface&&surface->parent,"invalid clear colour surface");
        require(surface->level==0,"rendering to non-base mip level is not implemented");
        return {1,surface->parent,surface->face};
    }
    void validate_clear_target(){
        (void)colour_clear_key();
        if(depth_target_==DepthBuffer)require(width_==back_w_&&height_==back_h_,"default depth dimensions mismatch");
        else if(depth_target_){const auto* d=object(depth_target_);require(d&&d->width==width_&&d->height==height_,"depth dimensions mismatch");}
    }
    void forget_draw_contents(){
        // Consecutive draws into the same target: its planes are already unknown.
        if(draw_caches&&contents_forgotten_)return;
        contents_forgotten_=true;
        clear_history_.invalidate(colour_clear_key());
        if(depth_target_){clear_history_.invalidate({2,depth_target_,0});clear_history_.invalidate({3,depth_target_,0});}
    }
    void clear_now(unsigned flags,unsigned c,float z,unsigned stencil){
        contents_forgotten_=false;
        validate_clear_target();
        const auto color_key=colour_clear_key();const GpuClearHistory::Key depth_key{2,depth_target_,0},stencil_key{3,depth_target_,0};
        unsigned depth_word;std::memcpy(&depth_word,&z,4);unsigned actual=flags;
        const bool full_depth=std::isfinite(z)&&z>=0&&z<=1;
        // The pinned clear draws a full-screen primitive using this depth.
        // A non-finite/out-of-range value cannot establish known plane data.
        if(!full_depth){
            if(flags&1)clear_history_.invalidate(color_key);
            if(flags&2)clear_history_.invalidate(depth_key);
            if(flags&4)clear_history_.invalidate(stencil_key);
        }
        if(full_depth&&!active_gpu_query_&&(flags&1)&&clear_history_.known(color_key,c)){actual&=~1u;++clear_planes_skipped_;}
        if(full_depth&&!active_gpu_query_&&depth_target_&&(flags&2)&&clear_history_.known(depth_key,depth_word)){actual&=~2u;++clear_planes_skipped_;}
        if(full_depth&&!active_gpu_query_&&depth_target_&&(flags&4)&&clear_history_.known(stencil_key,stencil&255)){actual&=~4u;++clear_planes_skipped_;}
        if(!actual){++clear_commands_skipped_;return;}
        refresh_program_=true;forget_gl_state();
        bind_target();glDisable(GL_SCISSOR_TEST);glDepthMask(GL_TRUE);glStencilMask(0xff);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
        const auto v=colour(c);glClearColor(v[0],v[1],v[2],v[3]);glClearDepthf(z);glClearStencil(stencil);
        GLbitfield mask=0;if(actual&1)mask|=GL_COLOR_BUFFER_BIT;if(actual&2)mask|=GL_DEPTH_BUFFER_BIT;if(actual&4)mask|=GL_STENCIL_BUFFER_BIT;
        glClear(mask);check_gl("clear");++clear_commands_;
        if(full_depth){
            if(flags&1)clear_history_.record(color_key,c);
            if(depth_target_&&(flags&2))clear_history_.record(depth_key,depth_word);
            if(depth_target_&&(flags&4))clear_history_.record(stencil_key,stencil&255);
        }
    }
    void flush_back_clear(){
        if(!pending_back_clear_.active||flushing_back_clear_)return;
        const auto pending=pending_back_clear_;pending_back_clear_.active=false;
        const auto old_color=colour_target_,old_depth=depth_target_,old_w=width_,old_h=height_;
        struct Restore {Device& d;unsigned c,z,w,h;~Restore(){d.colour_target_=c;d.depth_target_=z;d.width_=w;d.height_=h;d.flushing_back_clear_=false;}} restore{*this,old_color,old_depth,old_w,old_h};
        flushing_back_clear_=true;colour_target_=BackBuffer;depth_target_=DepthBuffer;width_=back_w_;height_=back_h_;
        clear_now(pending.flags,pending.colour,pending.depth,pending.stencil);
        gl_target_owner=nullptr;contents_forgotten_=false;   // the caller's own target is bound again by its next bind_target
    }
    std::uint64_t program_binds_{},program_reuses_{},default_attribute_writes_{};
    struct GpuQuery {GLuint id{};bool issued{};};
    std::vector<GpuQuery> gpu_queries_;std::uint32_t active_gpu_query_{};
    template<class Action> auto checked(Action&& action)->decltype(action()) {
        if(!errors.empty())throw std::runtime_error(errors.front());
        try{return action();}
        catch(const std::exception& e){errors.push_back(e.what());throw;}
    }
    void reflect_uniforms(GLuint p,std::uint32_t cubes){
        static constexpr const char* names[]{"PC","tfactor","bump","lum","konst","fogColour","fogParams","alphaTest","Cpacked","clipFix","viewport","WVP","WV","pointParams","pointScale"};
        if(p>=uniforms_.size())uniforms_.resize(std::size_t(p)+1);
        auto& state=uniforms_[p];state=ProgramUniforms{};
        for(unsigned i=0;i<UniformCount;++i){state.locations[i]=glGetUniformLocation(p,names[i]);++uniform_queries_;}
        unsigned unit=0;
        state.active_stages=0;
        state.stage_unit_base.fill(-1);
        glUseProgram(p);gl_current_program=p;refresh_program_=false;
        for(unsigned i=0;i<6;++i){
            state.textures[i].fill(-1);const bool cube=(cubes>>i)&1u;
            bool any=false;
            for(unsigned f=0;f<(cube?6u:1u);++f){
                const auto name="tex"+std::to_string(i)+(cube?"_"+std::to_string(f):"");
                const auto loc=glGetUniformLocation(p,name.c_str());state.textures[i][f]=loc;++uniform_queries_;
                if(loc>=0){
                    if(!any){state.stage_unit_base[i]=std::int8_t(unit);any=true;state.active_stages|=std::uint8_t(1u<<i);}
                    glUniform1i(loc,GLint(unit));++unit_writes_;
                    ++unit;
                }
            }
        }
    }
    void write_uniform(ProgramUniforms& state,UniformSlot slot,const float* data,unsigned count){
        const auto loc=state.locations[slot];if(loc<0||!count)return;
        if(state.values[slot].write(data,count,[&]{glUniform4fv(loc,count,data);}))++uniform_writes_;else ++uniform_reuses_;
    }
    ProgramUniforms& uniforms_of(GLuint p){return uniforms_[p];}
    void uniform4(GLuint p,UniformSlot slot,const float* data,unsigned count){write_uniform(uniforms_of(p),slot,data,count);}
    // Read actual shared-context state: START/game devices and raw blits can
    // alternate. Force a refresh at non-draw boundaries; otherwise selecting
    // an already current program would dirty every uniform in pinned vitaGL.
    void bind_draw_program(GLuint p){
        if(refresh_program_||gl_current_program!=p){glUseProgram(p);gl_current_program=p;refresh_program_=false;++program_binds_;}
        else ++program_reuses_;
    }
    void default_attributes(unsigned bound){
        // Every array was disabled before binding. Only shader inputs with no
        // bound stream consume a constant. Unused/bound registers never do.
        for(unsigned r=0;r<16;++r)if((active_vertex_->inputs&~bound)&(1u<<r)){
            glVertexAttrib4f(r,0,0,0,1);++default_attribute_writes_;
        }
    }
    void clip_fix(GLuint p){
        const float sx=(direct_display_&&colour_target_==BackBuffer)?(float(DisplayW)/float(back_w_)):1.f;
        const float sy=(direct_display_&&colour_target_==BackBuffer)?(float(DisplayH)/float(back_h_)):1.f;
        const float fix[]{1.f/(soft_viewport_.w*sx),1.f/(soft_viewport_.h*sy),0,0};
        uniform4(p,ClipFix,fix,1);
    }
    void sampler_parameter(unsigned stage,unsigned slot,GLenum name,GLint value){
        if(sampler_params_[stage][slot].write(value,[&]{glSamplerParameteri(samplers_[stage],name,value);}))++param_writes_;else ++param_reuses_;
    }
    GLuint upload_buffer(unsigned handle,GLenum target){
        const auto version=buffer_version(handle);
        if(handle<buffers_gpu_.size()&&buffers_gpu_[handle].valid&&buffers_gpu_[handle].version==version)return buffers_gpu_[handle].name;
        auto* b=object(handle);require(b&&b->kind==1&&!b->bytes.empty(),"invalid native vertex/index buffer");
        GLuint name=0;glGenBuffers(1,&name);require(name!=0,"native buffer allocation");
        if(target==GL_ARRAY_BUFFER)bind_array_buf(name);
        else if(target==GL_ELEMENT_ARRAY_BUFFER){bind_vao(0);bind_elem_buf(name);}
        else glBindBuffer(target,name);
        glBufferData(target,b->bytes.size(),b->bytes.data(),GL_STATIC_DRAW);check_gl("native buffer upload");
        if(handle>=buffers_gpu_.size())buffers_gpu_.resize(std::size_t(handle)+1);
        if(buffers_gpu_[handle].valid)retired_buffers_.push_back(buffers_gpu_[handle].name);
        else live_buffers_.push_back(handle);
        buffers_gpu_[handle]=GpuBuffer{name,version,b->bytes.size(),b->bytes.data(),0,0,true};++gpu_buffer_uploads_;gpu_buffer_bytes_+=b->bytes.size();return name;
    }
    std::size_t reserve_arena(std::size_t bytes,unsigned stride,GLuint p){
        require(query_fence.address!=nullptr,"missing fragment completion notification");
        auto plan=arena_banks_.reserve(bytes,stride,query_fence.value,*query_fence.address);
        if(plan.action!=GpuArenaBanks::Action::Ready){
            // Current-scene data has no completed notification yet. Preserve
            // the existing full drain for this case and for delayed GPU work.
            glFinish();check_gl("vertex arena reuse fence");
            arena_banks_.reset_after_finish(*query_fence.address);
            arena_bank_high_={};++vertex_arena_wraps_;
            refresh_program_=true;forget_gl_state();bind_draw_program(p);apply_state(p);
            plan=arena_banks_.reserve(bytes,stride,query_fence.value,*query_fence.address);
            require(plan.action==GpuArenaBanks::Action::Ready,"vertex arena unavailable after drain");
        }
        bool reused=false;
        for(unsigned bank=0;bank<2;++bank)if(plan.bank_mask&(1u<<bank)){
            const auto begin=std::max(plan.offset,bank*GpuArenaBanks::BankBytes);
            reused|=begin<arena_bank_high_[bank];
            arena_bank_high_[bank]=std::min(plan.offset+bytes,(bank+1)*GpuArenaBanks::BankBytes);
        }
        if(reused)++arena_bank_reuses_;
        return plan.offset;
    }
    void commit_arena(){
        // glDraw may itself end the preceding scene; stamp AFTER submission.
        require(query_fence.value!=UINT32_MAX,"vertex arena notification timeline exhausted");
        arena_banks_.commit(query_fence.value+1);
    }
    unsigned indexed_gpu(unsigned type,int base,unsigned start,unsigned primitives){
        require(type==4||type==5,"unsupported native indexed topology");
        require(base>=0&&base<=0x00ffffff,"native base vertex outside GXM encoding");
        const auto ib_ver=buffer_version(indices);
        const std::uint8_t* ib_data=nullptr;std::size_t ib_bytes=0;
        GpuBuffer* ib_gpu=nullptr;
        if(indices<buffers_gpu_.size()&&buffers_gpu_[indices].valid&&buffers_gpu_[indices].version==ib_ver){
            ib_gpu=&buffers_gpu_[indices];ib_data=ib_gpu->data_ptr;ib_bytes=ib_gpu->byte_size;
        }else{
            auto* ib=object(indices);
            require(ib&&ib->kind==1,"missing native indexed resources");
            ib_data=ib->bytes.data();ib_bytes=ib->bytes.size();
        }
        const std::uint64_t total=type==4?std::uint64_t(primitives)*3:std::uint64_t(primitives)+2;
        require(total&&total<=0x7fffffff&&start<=ib_bytes/2&&total<=ib_bytes/2-start,"native index range");
        // Reuse extrema only for this exact resource generation and range.
        // Writable locks/release invalidate before callers can change bytes.
        unsigned high;
        if(ib_gpu&&ib_gpu->last_ir_count==unsigned(total)&&ib_gpu->last_ir_start==start){
            high=ib_gpu->last_ir_high;
        }else{
            high=index_ranges_.get(indices,ib_ver,ib_data,ib_bytes,start,unsigned(total)).high;
            if(ib_gpu){ib_gpu->last_ir_start=start;ib_gpu->last_ir_count=unsigned(total);ib_gpu->last_ir_high=high;}
        }
        // The declaration walk (ranges, BGRA inputs, vertex program) depends on
        // the bound streams, declaration and vertex shader only: done again
        // when one of them changed, then one comparison per draw.
        const bool rebind=!draw_caches||streams_dirty_||gl_streams_owner!=this;
        bool layout_same=false,decl_vs_hit=false;
        std::array<GLuint,4> fast_vbo{};
        if(rebind){
        const auto* prev_sv=stream_vertex_;const auto prev_bgra=stream_bgra_;const auto prev_v5=stream_v5_min_alpha_;
        auto entry_matches=[&](const DeclVsCacheEntry& e)->bool{
            if(e.decl!=declaration||e.vs!=vertex_shader)return false;
            if(e.stream_mask==1u)return streams[0].offset==e.stream_off[0]&&streams[0].stride==e.stream_stride[0];
            for(unsigned s=0;s<4;++s)if((e.stream_mask&(1u<<s))&&(streams[s].offset!=e.stream_off[s]||streams[s].stride!=e.stream_stride[s]))return false;
            return true;
        };
        if(draw_caches&&active_decl_vs_idx_>=0&&active_decl_vs_idx_<int(decl_vs_cache_.size())&&entry_matches(decl_vs_cache_[active_decl_vs_idx_])){
            decl_vs_hit=true;
            layout_same=(gl_streams_owner==this);
        }else if(draw_caches){
            active_decl_vs_idx_=-1;
            auto& hint=decl_vs_hint_[((declaration*31u+vertex_shader)*2654435761u)>>26];
            if(hint<decl_vs_cache_.size()&&entry_matches(decl_vs_cache_[hint])){active_decl_vs_idx_=hint;decl_vs_hit=true;}
            else for(int idx=0;idx<int(decl_vs_cache_.size());++idx){
                if(entry_matches(decl_vs_cache_[idx])){active_decl_vs_idx_=idx;hint=std::uint8_t(idx);decl_vs_hit=true;break;}
            }
        }
        if(decl_vs_hit){
            const auto& e=decl_vs_cache_[active_decl_vs_idx_];
            cached_stream_mask_=e.stream_mask;
            auto check_stream=[&](unsigned s){
                const auto& st=streams[s];
                require(st.stride>0&&st.stride<=65535,"invalid native vertex stream");
                std::size_t vb_sz=0;
                const auto bv=buffer_version(st.buffer);
                if(st.buffer<buffers_gpu_.size()&&buffers_gpu_[st.buffer].valid&&buffers_gpu_[st.buffer].version==bv){
                    vb_sz=buffers_gpu_[st.buffer].byte_size;fast_vbo[s]=buffers_gpu_[st.buffer].name;
                }else{
                    auto* b=object(st.buffer);require(b&&b->kind==1,"invalid native vertex stream");
                    vb_sz=b->bytes.size();
                }
                require(e.stream_max_end[s]<=vb_sz,"native vertex range or GXM attribute offset");
                stream_bound_rem_[s]=vb_sz-e.stream_max_end[s];
                stream_bound_stride_[s]=st.stride;
            };
            if(e.stream_mask==1u)check_stream(0);
            else for(unsigned s=0;s<4;++s)if(e.stream_mask&(1u<<s))check_stream(s);
            stream_bounds_fast_=true;
            stream_vertex_=e.sv;stream_bgra_=e.bgra;
            stream_v5_min_alpha_=255;
            if(e.v5_bound&&(stream_vertex_->inputs&(1u<<5))){
                stream_v5_min_alpha_=vb_min_alpha(streams[e.v5_stream].buffer,e.v5_off,e.v5_stride,e.v5_type);
            }
        }else{
        active_decl_vs_idx_=-1;
        stream_bounds_fast_=false;
        auto* decl=object(declaration);auto* vs=object(vertex_shader);
        require(decl&&decl->kind==2&&vs&&vs->kind==3,"missing native indexed resources");
        native_bgra_=0;std::uint64_t limit=UINT64_MAX;
        unsigned v5_stream=0,v5_off=0,v5_stride=0,v5_type=0;bool v5_bound=false;
        unsigned nresolved=0;std::uint8_t smask=0;std::array<std::uint32_t,4> smax{};
        std::array<ResolvedAttr,16> raw_resolved{};
        for(const auto& e:decl->elements){
            if(e.stream==PcDeclEndStream)break;
            require(e.stream<streams.size()&&e.type<=5&&e.method==0,"unsupported native declaration element");
            const auto& st=streams[e.stream];auto* b=object(st.buffer);require(b&&b->kind==1&&st.stride>0&&st.stride<=65535,"invalid native vertex stream");
            const unsigned need=e.type<=3?4u*(e.type+1):4u;
            const auto fixed=std::uint64_t(st.offset)+e.offset+need;
            require(fixed<=b->bytes.size()&&std::uint64_t(st.offset)+e.offset<=65535,"native vertex range or GXM attribute offset");
            limit=std::min<std::uint64_t>(limit,(b->bytes.size()-fixed)/st.stride);
            if(e.stream<4u){smask|=std::uint8_t(1u<<e.stream);if(fixed>smax[e.stream])smax[e.stream]=std::uint32_t(fixed);}
            for(const auto& in:vs->program.inputs)if(in.usage==e.usage&&in.usage_index==e.usage_index){
                require(in.reg<16,"native vertex input register");
                if(e.type==4)native_bgra_|=1u<<in.reg;else native_bgra_&=~(1u<<in.reg);
                if(in.reg==5){v5_bound=true;v5_stream=e.stream;v5_off=st.offset+e.offset;v5_stride=st.stride;v5_type=e.type;}
                if(nresolved<16)raw_resolved[nresolved++]={in.reg,e.stream,st.offset+e.offset,GLint(e.type<=3?e.type+1:4),GLenum(e.type<=3?GL_FLOAT:GL_UNSIGNED_BYTE),GLboolean(e.type==4?GL_TRUE:GL_FALSE)};
            }
        }
        stream_vertex_=lookup_vertex_program(vertex_shader,vs->program,native_bgra_);
        stream_bgra_=native_bgra_;stream_vertex_limit_=limit;
        stream_v5_min_alpha_=255;
        if(v5_bound&&(stream_vertex_->inputs&(1u<<5))){
            stream_v5_min_alpha_=vb_min_alpha(streams[v5_stream].buffer,v5_off,v5_stride,v5_type);
        }
        unsigned filtered=0,binputs=0;
        for(unsigned i=0;i<nresolved;++i)if(stream_vertex_->inputs&(1u<<raw_resolved[i].reg)){
            cached_resolved_[filtered++]=raw_resolved[i];binputs|=1u<<raw_resolved[i].reg;
        }
        cached_decl_=declaration;cached_vs_=vertex_shader;cached_nresolved_=filtered;cached_bound_inputs_=binputs;
        cached_stream_mask_=smask;cached_stream_max_end_=smax;
        for(unsigned s=0;s<4;++s){cached_stream_off_[s]=streams[s].offset;cached_stream_stride_[s]=streams[s].stride;}
        cached_sv_=stream_vertex_;cached_bgra_=stream_bgra_;
        cached_v5_bound_=v5_bound;cached_v5_stream_=v5_stream;cached_v5_off_=v5_off;cached_v5_stride_=v5_stride;cached_v5_type_=v5_type;
        if(draw_caches&&decl_vs_cache_.size()<32u){
            GLuint vao=0;glGenVertexArrays(1,&vao);
            decl_vs_cache_.push_back({cached_decl_,cached_vs_,cached_stream_off_,cached_stream_stride_,cached_stream_max_end_,
                cached_resolved_,cached_nresolved_,cached_bgra_,cached_bound_inputs_,cached_v5_stream_,cached_v5_off_,
                cached_v5_stride_,cached_v5_type_,cached_stream_mask_,cached_v5_bound_,cached_sv_,vao,false,{},0});
            active_decl_vs_idx_=int(decl_vs_cache_.size())-1;
        }
        }
        if(stream_vertex_!=prev_sv||stream_bgra_!=prev_bgra||stream_v5_min_alpha_!=prev_v5)prog_dirty_=true;
        }
        native_bgra_=stream_bgra_;
        if(stream_bounds_fast_){
            const std::uint64_t idx=std::uint64_t(base)+high;
            if(cached_stream_mask_==1u){
                require(idx*stream_bound_stride_[0]<=stream_bound_rem_[0],"native vertex range or GXM attribute offset");
            }else{
                for(unsigned s=0;s<4;++s)if(cached_stream_mask_&(1u<<s))
                    require(idx*stream_bound_stride_[s]<=stream_bound_rem_[s],"native vertex range or GXM attribute offset");
            }
        }else{
            require(std::uint64_t(base)+high<=stream_vertex_limit_,"native vertex range or GXM attribute offset");
        }
        active_vertex_=stream_vertex_;native_vertices_=true;batch_rhw_=false;
        struct Reset {Device& d;~Reset(){d.native_vertices_=false;d.active_vertex_=nullptr;}} reset{*this};
        {OR2_VITA_PERF(Target);bind_target();}
        GLuint p;{OR2_VITA_PERF(Program);
        const auto ak=stream_vertex_->alpha_kind;
        const bool need_alpha=render[RS_ALPHATESTENABLE]!=0&&(tex_alpha_dirty_||(ak!=VertexAlphaKind::ConstOne&&
            (vs_alpha_dirty_||(vs_alpha_c0_dirty_&&(ak==VertexAlphaKind::LitC18C19||ak==VertexAlphaKind::LitC18C19NoC16||ak==VertexAlphaKind::LitV5)))));
        if(draw_caches&&last_indexed_prog_&&!prog_dirty_&&!need_alpha){
            p=last_indexed_prog_;
        }else{
            p=program();last_indexed_prog_=p;prog_dirty_=false;tex_alpha_dirty_=false;vs_alpha_dirty_=false;vs_alpha_c0_dirty_=false;
        }
        bind_draw_program(p);}
        apply_state(p);
        {OR2_VITA_PERF(Constants);
        auto& ustate=uniforms_of(p);
        const auto& cm=active_vertex_->const_mask;
        bool need_vc=false;
        if(p==last_vc_program_){
            need_vc=(((vs_dirty_bits_[0]&cm[0])|(vs_dirty_bits_[1]&cm[1])|(vs_dirty_bits_[2]&cm[2])|(vs_dirty_bits_[3]&cm[3]))!=0);
        }else if(ustate.vc_gen==0u){
            need_vc=true;
        }else if(ustate.vc_gen!=vs_const_gen_){
            const auto& cmap=active_vertex_->constants;
            for(unsigned i=0;i<cmap.size();++i)if(vs_reg_gen_[cmap[i]]>ustate.vc_gen){need_vc=true;break;}
            if(!need_vc)ustate.vc_gen=vs_const_gen_;
        }
        if(!draw_caches||need_vc){
            const auto& cmap=active_vertex_->constants;
            const auto loc=ustate.locations[VertexConstants];
            if(loc>=0&&!cmap.empty()){
                for(unsigned i=0;i<cmap.size();++i)packed_constants_[i]=vs_constants[cmap[i]];
                glUniform4fv(loc,cmap.size(),packed_constants_[0].data());
                ++uniform_writes_;
            }
            ustate.vc_gen=vs_const_gen_;
            vs_dirty_bits_[0]&=~cm[0];vs_dirty_bits_[1]&=~cm[1];vs_dirty_bits_[2]&=~cm[2];vs_dirty_bits_[3]&=~cm[3];
        }else ++uniform_reuses_;
        last_vc_program_=p;
        if(clip_fix_dirty_||p!=last_clip_prog_){clip_fix(p);last_clip_prog_=p;clip_fix_dirty_=false;}}
        OR2_VITA_PERF(Streams);
        const GLuint ebo=(ib_gpu&&ib_gpu->valid&&ib_gpu->version==ib_ver)?ib_gpu->name:upload_buffer(indices,GL_ELEMENT_ARRAY_BUFFER);
        if(draw_caches&&active_decl_vs_idx_>=0&&decl_vs_cache_[active_decl_vs_idx_].vao!=0){
            auto& e=decl_vs_cache_[active_decl_vs_idx_];
            if(rebind||!e.vao_ready){
                if(e.stream_mask==1u){if(!fast_vbo[0])fast_vbo[0]=upload_buffer(streams[0].buffer,GL_ARRAY_BUFFER);}
                else{for(unsigned s=0;s<4;++s)if((e.stream_mask&(1u<<s))&&!fast_vbo[s])fast_vbo[s]=upload_buffer(streams[s].buffer,GL_ARRAY_BUFFER);}
                bind_vao(e.vao);
                if(!e.vao_ready){
                    for(unsigned i=0;i<e.nresolved;++i){
                        const auto& a=e.resolved[i];
                        bind_array_buf(fast_vbo[a.stream]);
                        glEnableVertexAttribArray(a.reg);
                        glVertexAttribPointer(a.reg,a.gl_size,a.gl_type,a.gl_norm,e.stream_stride[a.stream],reinterpret_cast<const void*>(std::uintptr_t(a.offset)));
                    }
                    for(unsigned r=0;r<16;++r)if((e.sv->inputs&~e.bound_inputs)&(1u<<r)){
                        glVertexAttrib4f(r,0,0,0,1);++default_attribute_writes_;
                    }
                    e.bound_vbo=fast_vbo;e.vao_ready=true;
                }else{
                    bool any_vbo_change=false;
                    if(e.stream_mask==1u)any_vbo_change=(fast_vbo[0]!=e.bound_vbo[0]);
                    else for(unsigned s=0;s<4;++s)if((e.stream_mask&(1u<<s))&&fast_vbo[s]!=e.bound_vbo[s]){any_vbo_change=true;break;}
                    if(any_vbo_change){
                        for(unsigned i=0;i<e.nresolved;++i){
                            const auto& a=e.resolved[i];
                            const GLuint vbo=fast_vbo[a.stream];
                            if(vbo==e.bound_vbo[a.stream])continue;
                            bind_array_buf(vbo);
                            glVertexAttribPointer(a.reg,a.gl_size,a.gl_type,a.gl_norm,e.stream_stride[a.stream],reinterpret_cast<const void*>(std::uintptr_t(a.offset)));
                        }
                        if(e.stream_mask==1u)e.bound_vbo[0]=fast_vbo[0];
                        else for(unsigned s=0;s<4;++s)if(e.stream_mask&(1u<<s))e.bound_vbo[s]=fast_vbo[s];
                    }
                }
                streams_dirty_=false;gl_streams_owner=this;
            }else{
                bind_vao(e.vao);
            }
            if(e.bound_ebo!=ebo){glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,ebo);e.bound_ebo=ebo;}
            indices_dirty_=false;
        }else{
            bind_vao(0);
            if(rebind){
            if(layout_same){
                for(unsigned s=0;s<4;++s)if((cached_stream_mask_&(1u<<s))&&!fast_vbo[s])fast_vbo[s]=upload_buffer(streams[s].buffer,GL_ARRAY_BUFFER);
                for(unsigned i=0;i<cached_nresolved_;++i){
                    const auto& a=cached_resolved_[i];
                    const GLuint vbo=fast_vbo[a.stream];
                    if(vbo==bound_stream_vbo_[a.stream])continue;
                    bind_array_buf(vbo);
                    glVertexAttribPointer(a.reg,a.gl_size,a.gl_type,a.gl_norm,streams[a.stream].stride,reinterpret_cast<const void*>(std::uintptr_t(a.offset)));
                }
                for(unsigned s=0;s<4;++s)if(cached_stream_mask_&(1u<<s))bound_stream_vbo_[s]=fast_vbo[s];
            }else{
                bound_stream_vbo_.fill(0);
                for(unsigned s=0;s<4;++s)if((cached_stream_mask_&(1u<<s))&&!fast_vbo[s])fast_vbo[s]=upload_buffer(streams[s].buffer,GL_ARRAY_BUFFER);
                for(unsigned i=0;i<cached_nresolved_;++i){
                    const auto& a=cached_resolved_[i];
                    const auto& st=streams[a.stream];
                    const GLuint vbo=fast_vbo[a.stream];
                    bind_array_buf(vbo);enable_attrib(a.reg);
                    glVertexAttribPointer(a.reg,a.gl_size,a.gl_type,a.gl_norm,st.stride,reinterpret_cast<const void*>(std::uintptr_t(a.offset)));
                    bound_stream_vbo_[a.stream]=vbo;
                }
                retire_attribs(cached_bound_inputs_);
                default_attributes(cached_bound_inputs_);
            }
            streams_dirty_=false;gl_streams_owner=this;
            }
            if(indices_dirty_||!draw_caches){bind_elem_buf(ebo);indices_dirty_=false;}
        }
        forget_draw_contents();
        {OR2_VITA_PERF(GlDraw);glDrawElementsBaseVertex(type==4?GL_TRIANGLES:GL_TRIANGLE_STRIP,total,GL_UNSIGNED_SHORT,reinterpret_cast<const void*>(std::uintptr_t(start)*2),base);}check_gl("native indexed draw");
        if(dip_dirty_||!dip_last_count_){note_dip_state(primitives);dip_dirty_=false;}
        else *dip_last_count_+=primitives;
        triangles_drawn+=primitives;++gpu_draws_;++gpu_indexed_draws_;
#ifdef OR2_VITA_GPU_DIAGNOSTICS
        if(gpu_indexed_draws_%2000==1)sceClibPrintf("OR2 GPU INDEXED draws=%llu uploads=%llu bytes=%llu cpu_indexed_vertices=0\n",(unsigned long long)gpu_indexed_draws_,(unsigned long long)gpu_buffer_uploads_,(unsigned long long)gpu_buffer_bytes_);
#endif
        return 0;
    }
    void points_gpu(unsigned count,const void* data,unsigned stride){
        if(!count)return;
        require(fvf()==0x42&&vertex_shader==0,"unsupported point sprite layout/program");
        point_config_=gpu_point_config(render);
        auto vertices=gpu_point_inputs(count,data,stride);
        native_points_=true;
        struct Reset {Device& d;~Reset(){d.native_points_=false;}} reset{*this};
        immediate_gpu(4,count*2,vertices.data(),sizeof(GpuPointInput));
    }
    void immediate_gpu(unsigned type,unsigned primitives,const void* data,unsigned stride){
        if(!primitives)return;
        require(data!=nullptr,"missing GPU UP vertices");
        const auto& layout=lookup_up_layout(fvf(),stride,native_points_);
        const std::uint64_t total=type==4?std::uint64_t(primitives)*3:std::uint64_t(primitives)+2,bytes=total*stride;
        require(total<=65535&&bytes<=VertexArenaBytes,"GPU UP draw exceeds bounded arena/index range");
        auto* vs=layout.rhw?nullptr:object(vertex_shader);
        require(layout.rhw||!vertex_shader||(vs&&vs->kind==3),"invalid GPU UP vertex program");
        native_bgra_=0;native_up_fvf_=0;
        if(vs){
            for(const auto& e:layout.fields)for(const auto& in:vs->program.inputs)
                if(in.usage==e.usage&&in.usage_index==e.usage_index){require(in.reg<16,"GPU UP input register");if(e.type==4)native_bgra_|=1u<<in.reg;}
            active_vertex_=lookup_vertex_program(vertex_shader,vs->program,native_bgra_);
        }else if(native_points_){
            native_up_fvf_=fvf();active_vertex_=&point_program_;
        }else{
            native_up_fvf_=fvf();active_vertex_=lookup_up_fixed(fvf());
        }
        native_vertices_=true;batch_rhw_=layout.rhw;
        prog_dirty_=true;
        struct Reset {Device& d;~Reset(){d.native_vertices_=false;d.native_up_fvf_=0;d.active_vertex_=nullptr;d.prog_dirty_=true;}} reset{*this};
        {OR2_VITA_PERF(Target);bind_target();}
        GLuint p;{OR2_VITA_PERF(Program);p=program();bind_draw_program(p);}
        apply_state(p);
        {OR2_VITA_PERF(Constants);
        if(!layout.rhw&&(clip_fix_dirty_||p!=last_clip_prog_)){clip_fix(p);last_clip_prog_=p;clip_fix_dirty_=false;}
        if(vs){
            uniforms_of(p).vc_gen=0;last_vc_program_=0;
            for(unsigned i=0;i<active_vertex_->constants.size();++i)packed_constants_[i]=vs_constants[active_vertex_->constants[i]];
            uniform4(p,VertexConstants,packed_constants_[0].data(),active_vertex_->constants.size());
        }else if(layout.rhw){
            const float vp[]{soft_viewport_.x,soft_viewport_.y,soft_viewport_.w,soft_viewport_.h};uniform4(p,Viewport,vp,1);
        }else{
            const auto wvp=transform_wvp();std::array<float,16> columns{};
            for(unsigned j=0;j<4;++j)for(unsigned k=0;k<4;++k)columns[j*4+k]=wvp[k*4+j];
            uniform4(p,Wvp,columns.data(),4);
            if(native_points_){
                const float vp_w=(direct_display_&&colour_target_==BackBuffer)?(soft_viewport_.h*float(DisplayW)/float(DisplayH)):soft_viewport_.w;
                const float vp[]{soft_viewport_.x,soft_viewport_.y,vp_w,soft_viewport_.h};uniform4(p,Viewport,vp,1);
                std::array<float,16> wv{},cols{};
                for(unsigned i=0;i<4;++i)for(unsigned j=0;j<4;++j)for(unsigned k=0;k<4;++k)wv[i*4+j]+=transform_world[i*4+k]*transform_view[k*4+j];
                for(unsigned i=0;i<4;++i)for(unsigned j=0;j<4;++j)cols[i*4+j]=wv[j*4+i];
                for(auto v:wv)require(std::isfinite(v),"non-finite point world/view transform");
                for(auto v:wvp)require(std::isfinite(v),"non-finite point projection");
                uniform4(p,WorldView,cols.data(),4);uniform4(p,PointParams,point_config_.size.data(),1);uniform4(p,PointScale,point_config_.scale.data(),1);
            }
        }
        }
        OR2_VITA_PERF(Streams);
        // Align the byte cursor to this raw stride. Attribute offsets stay
        // relative to a vertex; DrawArrays(first) moves the GXM stream base.
        const auto at=reserve_arena(bytes,stride,p);
        gl_streams_owner=nullptr;
        bind_array_buf(vertex_arena_);
        auto* mapped=glMapBufferRange(GL_ARRAY_BUFFER,at,bytes,GL_MAP_WRITE_BIT|GL_MAP_UNSYNCHRONIZED_BIT);
        require(mapped!=nullptr,"UP vertex arena mapping");std::memcpy(mapped,data,bytes);require(glUnmapBuffer(GL_ARRAY_BUFFER)==GL_TRUE,"UP vertex arena unmapping");
        GLuint vao=0;bool described=false;
        if(draw_caches){
            for(const auto& e:up_vaos_)if(e.prog==active_vertex_&&e.stride==stride&&e.fvf==fvf()&&e.points==native_points_){vao=e.name;described=true;break;}
            if(!described&&up_vaos_.size()<32u){
                glGenVertexArrays(1,&vao);up_vaos_.push_back({fvf(),stride,native_points_,active_vertex_,vao});
            }
        }
        bind_vao(vao);
        if(!described){
            unsigned bound_inputs=0;
            for(const auto& e:layout.fields){
                auto bind=[&](unsigned reg){if(!(active_vertex_->inputs&(1u<<reg)))return;if(vao)glEnableVertexAttribArray(reg);else enable_attrib(reg);glVertexAttribPointer(reg,e.type==4?4:e.type+1,e.type==4?GL_UNSIGNED_BYTE:GL_FLOAT,e.type==4?GL_TRUE:GL_FALSE,stride,reinterpret_cast<const void*>(std::uintptr_t(e.offset)));bound_inputs|=1u<<reg;};
                if(vs){for(const auto& in:vs->program.inputs)if(in.usage==e.usage&&in.usage_index==e.usage_index)bind(in.reg);}
                else if(e.usage==0)bind(0);else if(e.usage==10)bind(e.usage_index+1);else if(native_points_&&e.usage==5)bind(2);else if(e.usage==5&&e.usage_index<6)bind(e.usage_index+3);
            }
            if(!vao)retire_attribs(bound_inputs);
            default_attributes(bound_inputs);
        }
        if(native_points_){glDisable(GL_CULL_FACE);gl_fixed_owner=nullptr;} // D3D point sprites ignore triangle culling.
        forget_draw_contents();
        {OR2_VITA_PERF(GlDraw);glDrawArrays(type==4?GL_TRIANGLES:type==5?GL_TRIANGLE_STRIP:GL_TRIANGLE_FAN,at/stride,total);}commit_arena();check_gl("GPU UP draw");
        triangles_drawn+=primitives;++gpu_draws_;++gpu_up_draws_;gpu_up_bytes_+=bytes;
#ifdef OR2_VITA_GPU_DIAGNOSTICS
        if(gpu_up_draws_%20000==1)sceClibPrintf("OR2 GPU UP draws=%llu bytes=%llu raw_vertices=1 cpu_vertex_execution=0\n",(unsigned long long)gpu_up_draws_,(unsigned long long)gpu_up_bytes_);
#endif
    }
    std::uint32_t empty(bool cube,unsigned w,unsigned h,unsigned levels,unsigned format){
        require(w&&h&&w<=4096&&h<=4096&&(format==21||format==22||format==23),"unsupported empty texture");
        if(!levels){levels=1;for(unsigned n=std::max(w,h);n>1;n>>=1)++levels;}
        Object o;o.kind=5;o.format=format;o.width=w;o.height=h;o.texture.cube=cube;o.texture.width=w;o.texture.height=h;o.texture.levels=levels;
        const unsigned faces=cube?6:1;o.texture.faces.resize(faces);o.rgba.resize(faces);
        for(unsigned f=0;f<faces;++f){unsigned lw=w,lh=h;for(unsigned l=0;l<levels;++l){o.texture.faces[f].push_back({lw,lh,{}});o.rgba[f].push_back({});lw=std::max(1u,lw>>1);lh=std::max(1u,lh>>1);}}
        return store_object(std::move(o));
    }
    std::uint8_t vb_min_alpha(unsigned handle,unsigned offset,unsigned stride,unsigned type){
        if(!stride)return 0;
        const auto version=buffer_version(handle);
        const auto key=(type<<28)|((stride&0x3fffu)<<14)|(offset&0x3fffu)|1u;
        if(handle<buffers_gpu_.size()&&buffers_gpu_[handle].valid&&buffers_gpu_[handle].version==version&&buffers_gpu_[handle].alpha_key==key)
            return buffers_gpu_[handle].min_alpha;
        auto* b=object(handle);if(!b||b->kind!=1)return 0;
        unsigned lo=255;
        if(type==4){
            for(std::size_t p=std::size_t(offset)+3;p<b->bytes.size();p+=stride){
                const unsigned a=b->bytes[p];if(a<lo){lo=a;if(!lo)break;}
            }
        }else if(type==3){
            for(std::size_t p=std::size_t(offset)+12;p+4<=b->bytes.size();p+=stride){
                float f=0.f;std::memcpy(&f,b->bytes.data()+p,4);
                const unsigned a=f<=0.f?0u:f>=1.f?255u:unsigned(std::floor(f*255.f));
                if(a<lo){lo=a;if(!lo)break;}
            }
        }else lo=0;
        if(handle<buffers_gpu_.size()&&buffers_gpu_[handle].valid&&buffers_gpu_[handle].version==version){
            buffers_gpu_[handle].alpha_key=key;buffers_gpu_[handle].min_alpha=std::uint8_t(lo);
        }
        return std::uint8_t(lo);
    }
    static std::uint8_t scan_texture_alpha(PcDdsTexture::Format fmt,const std::uint8_t* data,std::size_t size){
        if(!data||!size)return 0;
        unsigned lo=255;
        if(fmt==PcDdsTexture::Format::bc1){
            for(std::size_t i=0;i+8<=size;i+=8){
                const unsigned c0=data[i]|(unsigned(data[i+1])<<8),c1=data[i+2]|(unsigned(data[i+3])<<8);
                if(c0<=c1){
                    const std::uint32_t idx=std::uint32_t(data[i+4])|(std::uint32_t(data[i+5])<<8)|(std::uint32_t(data[i+6])<<16)|(std::uint32_t(data[i+7])<<24);
                    if((idx&0x55555555u)&((idx>>1)&0x55555555u))return 0;
                }
            }
            return 255;
        }
        if(fmt==PcDdsTexture::Format::bc2){
            for(std::size_t i=0;i+16<=size;i+=16){
                for(unsigned j=0;j<8;++j){
                    const unsigned b=data[i+j];
                    if(b==0xffu)continue;
                    const unsigned a0=(b&15u)*17u,a1=(b>>4)*17u;
                    if(a0<lo)lo=a0;
                    if(a1<lo)lo=a1;
                    if(!lo)return 0;
                }
            }
            return std::uint8_t(lo);
        }
        if(fmt==PcDdsTexture::Format::bc3){
            for(std::size_t i=0;i+16<=size;i+=16){
                const unsigned a0=data[i],a1=data[i+1];
                std::uint64_t bits=0;
                for(unsigned j=0;j<6;++j)bits|=std::uint64_t(data[i+2+j])<<(j*8u);
                unsigned lut[8];lut[0]=a0;lut[1]=a1;
                if(a0>a1){for(unsigned k=1;k<=6;++k)lut[1+k]=((7u-k)*a0+k*a1)/7u;}
                else{for(unsigned k=1;k<=4;++k)lut[1+k]=((5u-k)*a0+k*a1)/5u;lut[6]=0;lut[7]=255;}
                for(unsigned k=0;k<16;++k){const unsigned a=lut[(bits>>(k*3u))&7u];if(a<lo){lo=a;if(!lo)return 0;}}
            }
            return std::uint8_t(lo);
        }
        for(std::size_t i=3;i<size;i+=4){const unsigned a=data[i];if(a<lo){lo=a;if(!lo)return 0;}}
        return std::uint8_t(lo);
    }
    Texture& upload(std::uint32_t h){
        if(h<textures_gpu_.size()&&textures_gpu_[h].valid)return textures_gpu_[h];
        auto* o=object(h);require(o&&o->kind==5&&!o->texture.faces.empty(),"invalid texture handle");
        forget_gl_textures();check_gl("before texture upload");
        Texture t;t.cube=o->texture.cube;t.valid=true;t.min_alpha=255;t.levels=std::uint8_t(std::min<unsigned>(o->texture.levels,255u));glGenTextures(t.cube?6:1,t.names.data());t.name=t.names[0];
        for(unsigned f=0;f<o->texture.faces.size();++f)for(unsigned l=0;l<o->texture.faces[f].size();++l){
            glBindTexture(GL_TEXTURE_2D,t.names[f]);
            auto& image=o->texture.faces[f][l];const GLenum face=GL_TEXTURE_2D;
            const auto format=o->texture.format;
            if(!image.data.empty()&&(format==PcDdsTexture::Format::bc1||format==PcDdsTexture::Format::bc2||format==PcDdsTexture::Format::bc3)){
                if(t.min_alpha)t.min_alpha=std::min(t.min_alpha,scan_texture_alpha(format,image.data.data(),image.data.size()));
                const GLenum glformat=format==PcDdsTexture::Format::bc1?GL_COMPRESSED_RGBA_S3TC_DXT1_EXT:format==PcDdsTexture::Format::bc2?GL_COMPRESSED_RGBA_S3TC_DXT3_EXT:GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
                glCompressedTexImage2D(face,l,glformat,image.width,image.height,0,image.data.size(),image.data.data());
                // The next level may relocate/free this allocation. Complete
                // its queued transfer before vitaGL copies the old contents.
                require(sceGxmTransferFinish()>=0,"compressed texture transfer completion");
            }else{
                std::vector<std::uint8_t> decoded;if(!image.data.empty())decoded=pc_dds_rgba(o->texture,f,l);
                if(decoded.empty())t.min_alpha=0;
                else if(t.min_alpha)t.min_alpha=std::min(t.min_alpha,scan_texture_alpha(PcDdsTexture::Format::rgba8,decoded.data(),decoded.size()));
                glTexImage2D(face,l,GL_RGBA,image.width,image.height,0,GL_RGBA,GL_UNSIGNED_BYTE,decoded.empty()?nullptr:decoded.data());
            }
            if(const auto e=glGetError();e!=GL_NO_ERROR)
                require(false,"texture upload GL error "+std::to_string(e)+": "+std::to_string(image.width)+"x"+std::to_string(image.height)+
                    " format "+std::to_string(unsigned(format))+" level "+std::to_string(l)+"/"+std::to_string(o->texture.faces[f].size())+
                    " of "+std::to_string(o->texture.faces[f][0].width)+"x"+std::to_string(o->texture.faces[f][0].height)+
                    " face "+std::to_string(f)+"/"+std::to_string(o->texture.faces.size())+" bytes "+std::to_string(image.data.size()));
            texture_bytes+=image.data.size();std::vector<std::uint8_t>().swap(image.data);
        }
        const GLint init_min=o->texture.levels>1?GL_LINEAR_MIPMAP_LINEAR:GL_LINEAR;
        for(unsigned f=0;f<(t.cube?6u:1u);++f){glBindTexture(GL_TEXTURE_2D,t.names[f]);
            glTexParameteri(t.target,GL_TEXTURE_MIN_FILTER,init_min);
            glTexParameteri(t.target,GL_TEXTURE_MAG_FILTER,GL_LINEAR);}
        t.tex_params={GL_REPEAT,GL_REPEAT,GL_LINEAR,init_min};t.tex_params_valid=false;
        check_gl("texture upload");
#ifdef OR2_VITA_GPU_DIAGNOSTICS
        if(o->texture.format!=PcDdsTexture::Format::rgba8&&!t.cube){
            t.bytes=std::max(1u,(o->texture.width+3)/4)*std::max(1u,(o->texture.height+3)/4)*(o->texture.format==PcDdsTexture::Format::bc1?8:16);
            glBindTexture(GL_TEXTURE_2D,t.name);const auto* bytes=static_cast<const unsigned char*>(vglGetTexDataPointer(GL_TEXTURE_2D));
            require(bytes,"diagnostic texture pointer");t.hash=2166136261u;for(unsigned i=0;i<t.bytes;++i)t.hash=(t.hash^bytes[i])*16777619u;
        }
#endif
        if(h>=textures_gpu_.size())textures_gpu_.resize(std::size_t(h)+1);
        textures_gpu_[h]=t;live_textures_.push_back(h);
        return textures_gpu_[h];
    }
    void bind_target(){
        if(!flushing_back_clear_&&touches_default_storage()){flush_back_clear();back_clear_eligible_=false;}
        // The framebuffer this Device bound last is still bound, with the same
        // attachments: nothing to do (most draws follow another draw).
        const TargetKey wanted{colour_target_,depth_target_,width_,height_};
        if(draw_caches&&gl_target_owner==this&&wanted==bound_target_)return;
        if(direct_display_&&colour_target_==BackBuffer){
            require(depth_target_==DepthBuffer||depth_target_==0,"direct display requires default depth target");
            require(width_==back_w_&&height_==back_h_,"direct display dimensions mismatch");
            GLint current_fbo=0;glGetIntegerv(GL_FRAMEBUFFER_BINDING,&current_fbo);
            if(current_fbo!=0){refresh_program_=true;forget_gl_state();glBindFramebuffer(GL_FRAMEBUFFER,0);}
            bound_target_=wanted;gl_target_owner=this;
            return;
        }
        GLuint color=back_texture_;
        if(colour_target_!=BackBuffer){auto* s=object(colour_target_);require(s&&s->parent,"invalid active surface");
            require(s->level==0,"rendering to non-base mip level is not implemented");
            color=upload(s->parent).names[s->face];}
        GLuint depth=0;
        if(depth_target_==DepthBuffer){require(!direct_display_&&width_==back_w_&&height_==back_h_,"default depth dimensions mismatch");depth=back_depth_;}
        else if(depth_target_){auto* s=object(depth_target_);require(s&&s->width==width_&&s->height==height_,"depth dimensions mismatch");
            auto found=depths_.find(depth_target_);if(found==depths_.end()){glGenRenderbuffers(1,&depth);glBindRenderbuffer(GL_RENDERBUFFER,depth);glRenderbufferStorage(GL_RENDERBUFFER,GL_DEPTH24_STENCIL8,width_,height_);depths_.emplace(depth_target_,depth);}else depth=found->second;}
        GLuint fbo=back_fbo_;
        if(depth_target_!=DepthBuffer){const auto key=(std::uint64_t(depth_target_)<<32)|(std::uint64_t(width_)<<16)|height_;
            auto found=fbos_.find(key);if(found==fbos_.end()){glGenFramebuffers(1,&fbo);fbos_.emplace(key,fbo);}else fbo=found->second;}
        GLint current_fbo=0;glGetIntegerv(GL_FRAMEBUFFER_BINDING,&current_fbo);
        if(GLuint(current_fbo)!=fbo){refresh_program_=true;forget_gl_state();}
        glBindFramebuffer(GL_FRAMEBUFFER,fbo);
        auto attached=attachments_.find(fbo);
        if(attached==attachments_.end()||attached->second!=color){
            refresh_program_=true;forget_gl_state();glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,color,0);attachments_[fbo]=color;}
        glFramebufferRenderbuffer(GL_FRAMEBUFFER,GL_DEPTH_STENCIL_ATTACHMENT,GL_RENDERBUFFER,depth);
        require(glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE,"draw framebuffer incomplete");
        bound_target_=wanted;gl_target_owner=this;
    }
    void raster(const Vertex* vertices,unsigned n)override{
        require_cpu_raster();
        batch_rhw_=pretransformed_;if(n<3)return;
        auto push=[&](const Vertex& input){auto v=input;
            if(pretransformed_){const float w=1.f/v.pos[3];v.pos[0]=(2*(v.pos[0]+.5f-soft_viewport_.x)/soft_viewport_.w-1)*w;v.pos[1]=(1-2*(v.pos[1]+.5f-soft_viewport_.y)/soft_viewport_.h)*w;v.pos[2]=(2*v.pos[2]-1)*w;v.pos[3]=w;}
            else{v.pos[0]+=v.pos[3]/soft_viewport_.w;v.pos[1]-=v.pos[3]/soft_viewport_.h;v.pos[2]=2*v.pos[2]-v.pos[3];}
            batch_.push_back(v);};
        for(unsigned i=1;i+1<n;++i){push(vertices[0]);push(vertices[i]);push(vertices[i+1]);++triangles_drawn;
            if(batch_.size()>=16380)flush();}
    }
    // Measurement builds only: ux0:data/outrun2-vita/state/gpu_experiment.txt
    // holds bits that deliberately draw wrong pictures to split the GPU time
    // (1: no alpha test, so no discard; 2: every pixel program returns its
    // diffuse colour). Absent or 0: nothing changes.
    static unsigned gpu_experiment(){
#ifdef OR2_VITA_LIBPERF
        static const unsigned bits=[]{unsigned v=0;
            if(auto* in=std::fopen("ux0:data/outrun2-vita/state/gpu_experiment.txt","r")){if(std::fscanf(in,"%u",&v)!=1)v=0;std::fclose(in);}
            if(v)sceClibPrintf("OR2 GPU EXPERIMENT %u: pictures are wrong on purpose\n",v);
            return v;}();
        return bits;
#else
        return 0;
#endif
    }
    const PixelMeta& pixel_meta_for(std::uint32_t handle,const PcShaderProgram& p){
        if(handle<pixel_meta_.size()&&pixel_meta_[handle].valid)return pixel_meta_[handle];
        PixelMeta m{};m.valid=true;
        const bool v14=p.version==0xffff0104u;
        // 1. Determine which texture registers R[0..3] (PS1.4) or T[0..3] (PS1.1) are read after sampling.
        std::uint8_t used=0;
        for(auto id:p.blobs){
            if(v14&&id>=2&&id<=9)continue;
            if(!v14&&id>=8&&id<=15)continue;
            const char* body=v14?(id<std::size(Cg_ps14)?Cg_ps14[id]:""):(id<std::size(Cg_ps11)?Cg_ps11[id]:"");
            const std::string_view sv(body);
            for(unsigned s=0;s<4;++s){
                const char needle[5]={v14?'R':'T','[',char('0'+s),']','\0'};
                if(sv.find(needle)!=std::string_view::npos)used|=std::uint8_t(1u<<s);
            }
            if(!v14){
                if(sv.find("sample_stage(0")!=std::string_view::npos)used|=1u;
                if(sv.find("sample_stage(1")!=std::string_view::npos||sv.find("sample_bump(1")!=std::string_view::npos)used|=2u;
                if(sv.find("sample_stage(2")!=std::string_view::npos||sv.find("sample_bump(2")!=std::string_view::npos)used|=4u;
                if(sv.find("sample_stage(3")!=std::string_view::npos||sv.find("sample_bump(3")!=std::string_view::npos||sv.find("sample_vspec(3")!=std::string_view::npos)used|=8u;
            }
        }
        m.used_tex_mask=used;
        // 2. Track exact output alpha formula (product of d0.a and texture stage alphas) so draws
        //    whose minimum possible alpha satisfies RS_ALPHAFUNC/RS_ALPHAREF can omit discard (opaque HSR).
        bool known=true,r4_d0=false,r0_d0=false,one_minus_sq=false;
        std::uint8_t r4_tex=0,r0_tex=0;
        for(auto id:p.blobs){
            if(v14){
                switch(id){
                case 36:r4_d0=true;r4_tex=0;break;
                case 37:r4_d0=true;r4_tex=1u;break;
                case 38:r4_tex|=2u;break;
                case 39:r4_d0=false;r4_tex=2u;break;
                case 40:r4_d0=false;r4_tex=4u;break;
                case 41:r4_tex|=4u;break;
                case 43:r0_d0=r4_d0;r0_tex=r4_tex;break;
                default:{
                    if(id>=2&&id<=9)break;
                    const char* body=id<std::size(Cg_ps14)?Cg_ps14[id]:"";
                    const std::string_view sv(body);
                    if(sv.find("R[0]=")!=std::string_view::npos||sv.find("R[0].w")!=std::string_view::npos||
                       sv.find("R[4]=")!=std::string_view::npos||sv.find("R[4].w")!=std::string_view::npos)known=false;
                    break;
                }
                }
            }else{
                switch(id){
                case 0:r0_d0=true;r0_tex=0;break;
                case 1:r0_d0=true;r0_tex=1u;break;
                case 2:r0_d0=true;r0_tex=3u;break;
                case 3:r0_d0=true;r0_tex=7u;break;
                case 4:r0_d0=true;r0_tex=15u;break;
                case 42:r0_d0=true;r0_tex=0;break;
                case 43:r0_d0=true;r0_tex=1u;break;
                case 44:r0_tex|=2u;break;
                case 45:r0_d0=false;r0_tex=2u;break;
                case 46:r0_d0=false;r0_tex=4u;break;
                case 47:r0_tex|=4u;break;
                case 49:break; // R[0].w = R[0].w
                case 52:r0_d0=false;r0_tex=1u;break;
                case 54:r0_d0=true;r0_tex=1u;one_minus_sq=true;break;
                case 56:r0_d0=true;r0_tex=0;break;
                default:{
                    if(id>=8&&id<=15)break;
                    const char* body=id<std::size(Cg_ps11)?Cg_ps11[id]:"";
                    const std::string_view sv(body);
                    if(sv.find("R[0]=")!=std::string_view::npos||sv.find("R[0].w")!=std::string_view::npos)known=false;
                    break;
                }
                }
            }
        }
        m.alpha_known=known&&(r0_d0||r0_tex!=0);
        m.alpha_d0=r0_d0;m.alpha_tex_mask=r0_tex;m.alpha_one_minus_sq=one_minus_sq;
        if(handle>=pixel_meta_.size())pixel_meta_.resize(std::size_t(handle)+1);
        pixel_meta_[handle]=m;return pixel_meta_[handle];
    }
    float min_d0_alpha()const{
        if(!native_vertices_||!active_vertex_)return 0.f;
        const float v5=float(stream_v5_min_alpha_)*(1.f/255.f);
        auto lit_bound=[&](float r8,float r9,float c16)->float{
            const float c0=vs_constants[0][3],c20=vs_constants[20][3],c21=vs_constants[21][3],c26=vs_constants[26][3],c27=vs_constants[27][3];
            // When C26.w == 0 and R9.w*C21.w >= 0, max(x, C0.w) >= C0.w holds for all real x.
            if(c26!=0.f||r9*c21<0.f)return 0.f;
            return c0*(r9*c21)+(c27*r8+c20)*c16;
        };
        float lo=0.f;
        switch(active_vertex_->alpha_kind){
        case VertexAlphaKind::ConstOne:lo=1.f;break;
        case VertexAlphaKind::ConstC18:lo=vs_constants[18][3];break;
        case VertexAlphaKind::V5MulC18:lo=std::min(v5*vs_constants[18][3],vs_constants[18][3]);break;
        case VertexAlphaKind::C18MulC10:lo=vs_constants[18][3]*vs_constants[10][3];break;
        case VertexAlphaKind::V5Direct:lo=v5;break;
        case VertexAlphaKind::LitC18C19:lo=lit_bound(vs_constants[19][3],vs_constants[18][3],vs_constants[16][3]);break;
        case VertexAlphaKind::LitC18C19NoC16:lo=lit_bound(vs_constants[19][3],vs_constants[18][3],1.f);break;
        case VertexAlphaKind::LitV5:lo=std::min(lit_bound(v5,v5,vs_constants[16][3]),lit_bound(1.f,1.f,vs_constants[16][3]));break;
        default:return 0.f;
        }
        return std::isfinite(lo)?std::clamp(lo,0.f,1.f):0.f;
    }
    unsigned stage_min_alpha(unsigned s){
        const auto h=textures[s];if(!h)return 255u; // unbound sample_stage returns (0,0,0,1)
        if(h<textures_gpu_.size()&&textures_gpu_[h].valid)return textures_gpu_[h].min_alpha;
        const auto* o=object(h);if(!o)return 255u;
        return upload(h).min_alpha;
    }
    unsigned pixel_alpha_func(){
        if(gpu_experiment()&1u)return 0;
        const bool enabled=render[RS_ALPHATESTENABLE]!=0;
        if(!(!enabled||(render[RS_ALPHAFUNC]>=1&&render[RS_ALPHAFUNC]<=8)))require(false,"unsupported alpha function "+std::to_string(render[RS_ALPHAFUNC]));
        const unsigned fn=gpu_alpha_func(enabled,render[RS_ALPHAFUNC]);
        if(fn==0||fn==1)return fn;
        const unsigned ref=render[RS_ALPHAREF]&255u;
        if((fn==7&&ref==0)||(fn==4&&ref==255)){++alpha_elided_;return 0;}
        if(fn==7||fn==5){
            // Compute proven lower bound on output alpha in [0..255].
            float lo=-1.f;
            const PixelMeta* meta_ptr=nullptr;
            if(pixel_shader){
                if(pixel_shader<pixel_meta_.size()&&pixel_meta_[pixel_shader].valid)meta_ptr=&pixel_meta_[pixel_shader];
                else if(const auto* shader=object(pixel_shader))meta_ptr=&pixel_meta_for(pixel_shader,shader->program);
            }
            if(meta_ptr){
                const auto& meta=*meta_ptr;
                if(meta.alpha_known){
                    lo=meta.alpha_d0?min_d0_alpha():1.f;
                    for(unsigned m=meta.alpha_tex_mask;m;m&=m-1u)lo*=float(stage_min_alpha(unsigned(__builtin_ctz(m))))*(1.f/255.f);
                    if(meta.alpha_one_minus_sq){const float q=1.f-lo;lo=1.f-q*q;}
                }
            }else{
                // FFP alpha lower bound across active stages.
                float cur=min_d0_alpha();bool ok=true;
                for(unsigned i=0;i<4;++i){
                    const auto& s=stage[i];const unsigned op=s[1],aop=s[4];if(op<=1)break;
                    if(s[28]==5){ok=false;break;}
                    if(aop<=1)continue;
                    if(op==24){ok=false;break;}
                    auto eval_arg=[&](unsigned a)->float{
                        if(a&16u){ok=false;return 0.f;}
                        const unsigned k=a&15u;
                        if(k==0)return min_d0_alpha();
                        if(k==1)return cur;
                        if(k==2)return textures[i]?float(stage_min_alpha(i))*(1.f/255.f):1.f;
                        if(k==3)return float((render[RS_TEXTUREFACTOR]>>24)&255u)*(1.f/255.f);
                        ok=false;return 0.f;
                    };
                    if(aop==2)cur=eval_arg(s[5]);
                    else if(aop==3)cur=eval_arg(s[6]);
                    else if(aop==4)cur=eval_arg(s[5])*eval_arg(s[6]);
                    else{ok=false;break;}
                    if(!ok)break;
                }
                if(ok)lo=cur;
            }
            if(lo>=0.f){
                const unsigned min_a8=lo>=1.f?255u:unsigned(lo*255.f);
                if((fn==7&&min_a8>=ref)||(fn==5&&min_a8>ref)){++alpha_elided_;return 0;}
            }
        }
        ++alpha_kept_;
        return fn;
    }
    int pixel_fog_mode()const{return gpu_fog_mode(render[RS_FOGENABLE]!=0,render[RS_FOGTABLEMODE]);}
    static void replace_all(std::string& s,const char* from,const std::string& to){
        const std::size_t flen=std::strlen(from);
        for(std::size_t pos=0;(pos=s.find(from,pos))!=std::string::npos;pos+=to.size())s.replace(pos,flen,to);
    }
    static std::string ffp_arg_expr(unsigned a,unsigned s){
        std::string r="current";
        const unsigned k=a&15u;
        if(k==0)r="v_d0";else if(k==2)r="texel";else if(k==3)r="tfactor";
        else if(k==4)r="v_d1";else if(k==5)r="temp";else if(k==6)r="konst["+std::to_string(s)+"]";
        if(a&16u)r="(half4(1.0)-"+r+")";
        if(a&32u)r="("+r+").wwww";
        return r;
    }
    static std::string ffp_op_expr(unsigned op,const std::string& a,const std::string& b,const std::string& c){
        switch(op){
        case 2:return b;case 3:return c;case 4:return "("+b+"*"+c+")";case 5:return "("+b+"*"+c+"*2.0)";case 6:return "("+b+"*"+c+"*4.0)";
        case 7:return "("+b+"+"+c+")";case 8:return "("+b+"+"+c+"-0.5)";case 9:return "(("+b+"+"+c+"-0.5)*2.0)";case 10:return "("+b+"-"+c+")";
        case 11:return "("+b+"+"+c+"-"+b+"*"+c+")";case 12:return "lerp("+c+","+b+",v_d0.w)";case 13:return "lerp("+c+","+b+",texel.w)";
        case 14:return "lerp("+c+","+b+",tfactor.w)";case 15:return "("+b+"+"+c+"*(1.0-texel.w))";case 16:return "lerp("+c+","+b+",current.w)";
        case 18:return "("+b+"+"+b+".wwww*"+c+")";case 19:return "("+b+"*"+c+"+"+b+".wwww)";case 20:return "("+b+"+(1.0-"+b+".wwww)*"+c+")";
        case 21:return "((1.0-"+b+")*"+c+"+"+b+".wwww)";case 24:return "half4(4.0*dot("+b+".xyz-0.5,"+c+".xyz-0.5))";
        case 25:return "("+a+"+"+b+"*"+c+")";case 26:return "("+a+"*"+b+"+(1.0-"+a+")*"+c+")";
        default:return "half4(0,0,0,0)";
        }
    }
    std::string shader_source(unsigned afunc){
        const auto* shader=object(pixel_shader);const bool programmable=shader!=nullptr;
        if(programmable)require(shader->kind==4&&(shader->program.version==0xffff0101u||shader->program.version==0xffff0104u),"unsupported pixel program");
        const int fmode=pixel_fog_mode();
        std::array<bool,6> is_cube{};std::array<bool,6> has_tex{};
        for(unsigned i=0;i<6;++i){const auto* t=object(textures[i]);has_tex[i]=t!=nullptr;is_cube[i]=t&&t->texture.cube;}
        auto sample_expr=[&](unsigned s,const std::string& coord)->std::string{
            if(!has_tex[s])return "half4(0,0,0,1)";
            if(is_cube[s])return "cube"+std::to_string(s)+"(("+coord+").xyz)";
            return "tex2D(tex"+std::to_string(s)+",("+coord+").xy)";
        };
        std::string body;
        std::string result_var;
        if(programmable){
            const auto& p=shader->program;const bool v14=p.version==0xffff0104u;
            const auto& meta=pixel_meta_for(pixel_shader,p);
            for(auto id:p.blobs){
                if(v14&&id>=2&&id<=9){
                    static constexpr std::uint8_t mask14[8]={1,3,5,7,8,9,11,15};
                    const std::uint8_t emit=mask14[id-2]&meta.used_tex_mask;
                    for(unsigned s=0;s<4;++s)if(emit&(1u<<s))body+="R"+std::to_string(s)+"="+sample_expr(s,"v_t"+std::to_string(s))+";\n";
                    continue;
                }
                if(!v14&&id>=8&&id<=15){
                    static constexpr std::uint8_t mask11[8]={1,3,5,7,8,9,11,15};
                    const std::uint8_t emit=mask11[id-8]&meta.used_tex_mask;
                    for(unsigned s=0;s<4;++s)if(emit&(1u<<s))body+="T"+std::to_string(s)+"="+sample_expr(s,"v_t"+std::to_string(s))+";\n";
                    continue;
                }
                const char* raw=nullptr;
                if(!v14){require(id<std::size(Cg_ps11),"unknown PS1.1 blob");raw=Cg_ps11[id];}
                else{require(id<std::size(Cg_ps14),"unknown PS1.4 blob");raw=Cg_ps14[id];}
                std::string b(raw);
                for(unsigned s=0;s<4;++s){
                    const std::string call14="sample_stage("+std::to_string(s)+",T["+std::to_string(s)+"])";
                    const std::string call11="sample_stage("+std::to_string(s)+",TC["+std::to_string(s)+"])";
                    const std::string rep=sample_expr(s,"v_t"+std::to_string(s));
                    replace_all(b,call14.c_str(),rep);
                    replace_all(b,call11.c_str(),rep);
                }
                replace_all(b,"VC[0]","v_d0");replace_all(b,"VC[1]","v_d1");
                for(unsigned i=0;i<6;++i){
                    const std::string r="R["+std::to_string(i)+"]",tc="TC["+std::to_string(i)+"]",t="T["+std::to_string(i)+"]";
                    replace_all(b,r.c_str(),"R"+std::to_string(i));
                    replace_all(b,tc.c_str(),"v_t"+std::to_string(i));
                    if(!v14)replace_all(b,t.c_str(),"T"+std::to_string(i));
                }
                for(unsigned i=0;i<4;++i){const std::string m="M3["+std::to_string(i)+"]";replace_all(b,m.c_str(),"M3_"+std::to_string(i));}
                if(b.find("sample_vspec")==std::string::npos&&b.find("sample_bump")==std::string::npos){
                    replace_all(b,"float4","half4");replace_all(b,"float3","half3");replace_all(b,"float2","half2");
                }
                body+="{\n"+b+"}\n";
            }
            result_var="R0";
        }else{
            body+="half4 current=v_d0;\n";
            bool need_temp=false;
            std::string stages_code;
            for(unsigned i=0;i<4;++i){
                const auto& s=stage[i];const auto op=s[1],aop=s[4];if(op<=1)break;
                const auto valid=[](unsigned v){return (v>=2&&v<=16)||(v>=18&&v<=21)||v==24||v==25||v==26;};
                require(valid(op)&&(aop<=1||valid(aop)),"unsupported fixed texture operation");require(s[11]<6&&!s[24],"unsupported fixed texture coordinate transform");
                const bool noop_c=(op==3&&((s[3]&63u)==1u));
                const bool noop_a=(aop<=1||(aop==3&&((s[6]&63u)==1u)));
                if(noop_c&&noop_a&&s[28]!=5)continue;
                std::string c_expr=ffp_op_expr(op,ffp_arg_expr(s[26],i),ffp_arg_expr(s[2],i),ffp_arg_expr(s[3],i));
                std::string a_expr;
                if(aop>1&&op!=24)a_expr=ffp_op_expr(aop,ffp_arg_expr(s[27],i),ffp_arg_expr(s[5],i),ffp_arg_expr(s[6],i));
                const bool uses_tex=(c_expr.find("texel")!=std::string::npos)||(a_expr.find("texel")!=std::string::npos);
                stages_code+="{";
                if(uses_tex){
                    stages_code+="half4 texel="+(has_tex[i]?sample_expr(i,"v_t"+std::to_string(s[11])):"half4(1,1,1,1)")+";";
                }
                stages_code+="half4 r=saturate("+c_expr+");";
                if(aop<=1)stages_code+="r.w=current.w;";
                else if(op==24)stages_code+="r.w=r.x;";
                else stages_code+="r.w=saturate(("+a_expr+").w);";
                require(s[28]==0||s[28]==1||s[28]==5,"unsupported fixed stage destination");
                if(s[28]==5){need_temp=true;stages_code+="temp=r;}\n";}
                else stages_code+="current=r;}\n";
            }
            if(need_temp)body+="half4 temp=half4(0,0,0,0);\n";
            body+=stages_code;
            if(render[RS_SPECULARENABLE])body+="current.rgb+=v_d1.rgb;\n";
            result_var="current";
        }
        // Finish pixel (saturate, clip-based alpha test, optional fog)
        body+="half4 outc=saturate("+result_var+");\n";
        if(afunc==1)body+="discard;\n";
        else if(afunc==2)body+="clip(alphaTest.z-outc.a);\n";
        else if(afunc==3)body+="clip(0.0019607843-abs(outc.a-alphaTest.y*0.0039215686));\n";
        else if(afunc==4)body+="clip(alphaTest.w-outc.a);\n";
        else if(afunc==5)body+="clip(outc.a-alphaTest.w);\n";
        else if(afunc==6)body+="clip(abs(outc.a-alphaTest.y*0.0039215686)-0.0019607843);\n";
        else if(afunc==7)body+="clip(outc.a-alphaTest.z);\n";
        if(fmode>=0){
            if(fmode==0)body+="outc.rgb=lerp(fogColour.rgb,outc.rgb,saturate(v_fog));\n";
            else if(fmode==1)body+="outc.rgb=lerp(fogColour.rgb,outc.rgb,saturate(exp(-fogParams.z*v_dist)));\n";
            else if(fmode==2)body+="{float d=fogParams.z*v_dist;outc.rgb=lerp(fogColour.rgb,outc.rgb,saturate(exp(-d*d)));}\n";
            else body+="outc.rgb=lerp(fogColour.rgb,outc.rgb,saturate((fogParams.w-v_dist)/(fogParams.w-fogColour.w)));\n";
        }
        body+="return float4(outc);\n";

        // Assemble minimal header: only needed uniforms, samplers, helpers, and varyings.
        const bool need_bump=body.find("sample_bump(")!=std::string::npos;
        const bool need_vspec=body.find("sample_vspec(")!=std::string::npos;
        const bool need_sample_stage=need_bump||need_vspec;
        std::string header;
        for(unsigned i=0;i<6;++i){
            const std::string tname="tex"+std::to_string(i),cname="cube"+std::to_string(i)+"(";
            const bool used=need_sample_stage||(body.find(tname)!=std::string::npos)||(body.find(cname)!=std::string::npos);
            if(!used)continue;
            if(is_cube[i]){
                for(unsigned f=0;f<6;++f)header+="uniform sampler2D "+tname+"_"+std::to_string(f)+";\n";
                const std::string pfx=tname+"_";
                header+="half4 cube"+std::to_string(i)+"(float3 c){float3 a=abs(c);\n";
                header+="if(a.x>=a.y&&a.x>=a.z){if(a.x==0)return half4(0,0,0,1);float k=0.5/a.x;if(c.x>=0)return tex2D("+pfx+"0,float2(-c.z,-c.y)*k+0.5);return tex2D("+pfx+"1,float2(c.z,-c.y)*k+0.5);}\n";
                header+="if(a.y>=a.z){float k=0.5/a.y;if(c.y>=0)return tex2D("+pfx+"2,float2(c.x,c.z)*k+0.5);return tex2D("+pfx+"3,float2(c.x,-c.z)*k+0.5);}\n";
                header+="float k=0.5/a.z;if(c.z>=0)return tex2D("+pfx+"4,float2(c.x,-c.y)*k+0.5);return tex2D("+pfx+"5,float2(-c.x,-c.y)*k+0.5);}\n";
            }else if(has_tex[i]){
                header+="uniform sampler2D "+tname+";\n";
            }
        }
        if(need_sample_stage){
            header+="half4 sample_stage(int n,float4 c){\n";
            for(unsigned i=0;i<6;++i)header+="if(n=="+std::to_string(i)+")return "+sample_expr(i,"c")+";\n";
            header+="return half4(0,0,0,0);}\n";
        }
        if(body.find("PC[")!=std::string::npos)header+="uniform half4 PC[8];\n";
        if(need_bump)header+="uniform float4 bump[8],lum[8];\n";
        if(body.find("konst[")!=std::string::npos)header+="uniform half4 konst[4];\n";
        if(body.find("tfactor")!=std::string::npos)header+="uniform half4 tfactor;\n";
        if(fmode>=0)header+="uniform float4 fogColour,fogParams;\n";
        if(afunc>=2&&afunc<=7)header+="uniform float4 alphaTest;\n";
        if(body.find("greaterThan(")!=std::string::npos)header+="half4 greaterThan(half4 a,half4 b){return half4(a.x>b.x?1:0,a.y>b.y?1:0,a.z>b.z?1:0,a.w>b.w?1:0);}\n";
        if(need_bump)header+="half4 sample_bump(int n,float4 tc,half4 t){float4 m=bump[n];float2 uv=tc.xy+float2(m.x*t.x+m.z*t.y,m.y*t.x+m.w*t.y);half4 c=sample_stage(n,float4(uv,0,1));c.rgb*=saturate(t.z*lum[n].x+lum[n].y);return c;}\n";
        if(need_vspec)header+="half4 sample_vspec(int n,float3 normal,float3 eye){return sample_stage(n,float4(2.0*normal*dot(normal,eye)/dot(normal,normal)-eye,1));}\n";

        // Build main() signature with ONLY actually referenced varyings.
        std::string params;
        auto add_param=[&](const std::string& p){if(!params.empty())params+=",";params+=p;};
        if(body.find("v_d0")!=std::string::npos)add_param("fixed4 v_d0:COLOR0");
        if(body.find("v_d1")!=std::string::npos)add_param("fixed4 v_d1:COLOR1");
        for(unsigned i=0;i<6;++i){
            const std::string vn="v_t"+std::to_string(i);
            if(body.find(vn)==std::string::npos)continue;
            const bool need4=(body.find(vn+".w")!=std::string::npos)||(body.find(vn+",")!=std::string::npos);
            const bool need3=is_cube[i]||(body.find(vn+".xyz")!=std::string::npos)||(body.find(vn+".z")!=std::string::npos);
            add_param(std::string(need4?"float4 ":need3?"float3 ":"float2 ")+vn+":TEXCOORD"+std::to_string(i));
        }
        if(fmode==0)add_param("half v_fog:TEXCOORD6");
        if(fmode>=1)add_param("float v_dist:TEXCOORD7");

        // Local register declarations (only those actually used).
        std::string locals;
        if(programmable){
            for(unsigned i=0;i<6;++i){const std::string rn="R"+std::to_string(i);if(body.find(rn)!=std::string::npos)locals+="half4 "+rn+"=half4(0,0,0,0);\n";}
            for(unsigned i=0;i<6;++i){const std::string tn="T"+std::to_string(i);if(body.find(tn)!=std::string::npos)locals+="half4 "+tn+"=half4(0,0,0,0);\n";}
            for(unsigned i=0;i<4;++i){const std::string mn="M3_"+std::to_string(i);if(body.find(mn)!=std::string::npos)locals+="float "+mn+"=0;\n";}
        }
        return header+"float4 main("+params+"):COLOR{\n"+locals+body+"}\n";
    }
    static std::size_t hash_fast_prog(const FastProgKey& k){
        std::uint32_t h=2166136261u;
        for(auto v:k){h^=v;h*=16777619u;}
        return std::size_t(h^(h>>9))&(FastProgSlots-1);
    }
    std::uint32_t blend_key()const{
        std::uint32_t k=render[RS_COLORWRITEENABLE]&15u;
        if(render[RS_ALPHABLENDENABLE]){
            k|=1u<<4;
            k|=(render[RS_SRCBLEND]&15u)<<5;
            k|=(render[RS_DESTBLEND]&15u)<<9;
            k|=(render[RS_BLENDOP]&7u)<<13;
            if(render[RS_SEPARATEALPHABLENDENABLE]){
                k|=1u<<16;
                k|=(render[RS_SRCBLENDALPHA]&15u)<<17;
                k|=(render[RS_DESTBLENDALPHA]&15u)<<21;
                k|=(render[RS_BLENDOPALPHA]&7u)<<25;
            }
        }
        return k;
    }
    GLuint program(){
        // Only these states change generated source or vitaGL's patched fragment blend_info.
        // Keeping a separate GL program per blend_key avoids sceGxmShaderPatcherCreateFragmentProgram
        // re-patching on every opaque <-> transparent transition.
        const bool programmable=pixel_shader&&((pixel_shader<pixel_meta_.size()&&pixel_meta_[pixel_shader].valid)||object(pixel_shader)!=nullptr);
        const unsigned afunc=pixel_alpha_func();
        if(blend_key_dirty_){cached_blend_key_=blend_key();blend_key_dirty_=false;}
        const std::uint32_t bkey=cached_blend_key_;
        if(programmable){
            FastProgKey fk;
            fk[0]=native_vertices_;
            fk[1]=native_vertices_&&!native_up_fvf_?vertex_shader:0;
            fk[2]=native_up_fvf_;fk[3]=native_points_;
            fk[4]=native_vertices_?native_bgra_:0;
            fk[5]=pixel_shader;
            fk[6]=afunc;fk[7]=std::uint32_t(pixel_fog_mode());
            for(unsigned i=0;i<6;++i){
                const auto h=textures[i];
                if(!h)fk[8+i]=0;
                else if(h<textures_gpu_.size()&&textures_gpu_[h].valid)fk[8+i]=textures_gpu_[h].cube?2u:1u;
                else{const auto* t=object(h);fk[8+i]=!t?0u:t->texture.cube?2u:1u;}
            }
            fk[14]=bkey;
            if(last_fast_prog_&&fk==last_fast_key_)return last_fast_prog_;
            const std::size_t h=hash_fast_prog(fk);
            for(std::size_t i=h;;i=(i+1)&(FastProgSlots-1)){
                const auto& slot=fast_progs_[i];
                if(!slot.prog)break;
                if(slot.key==fk){last_fast_key_=fk;last_fast_prog_=slot.prog;return slot.prog;}
            }
            ProgramKey key{};std::copy(fk.begin(),fk.end(),key.begin());
            const GLuint p=program_for(key,afunc,bkey);
            for(std::size_t i=h;;i=(i+1)&(FastProgSlots-1)){
                if(!fast_progs_[i].prog){fast_progs_[i]={fk,p};break;}
            }
            last_fast_key_=fk;last_fast_prog_=p;return p;
        }
        ProgramKey key{};unsigned k=0;
        key[k++]=native_vertices_;
        key[k++]=native_vertices_&&!native_up_fvf_?vertex_shader:0;
        key[k++]=native_up_fvf_;key[k++]=native_points_;
        key[k++]=native_vertices_?native_bgra_:0;
        key[k++]=0;
        key[k++]=afunc;key[k++]=std::uint32_t(pixel_fog_mode());
        for(unsigned i=0;i<6;++i){const auto* t=object(textures[i]);key[k++]=!t?0:t->texture.cube?2:1;}
        key[k++]=bkey;
        key[k++]=render[RS_SPECULARENABLE]!=0;
        for(unsigned i=0;i<4;++i)for(unsigned field:{1,2,3,4,5,6,11,24,26,27,28})key[k++]=stage[i][field];
        // Consecutive draws usually share a pipeline: skip the ordered-map
        // search when every source-selecting input equals the last draw's.
        if(last_program_&&key==last_program_key_)return last_program_;
        last_program_key_=key;last_program_=program_for(key,afunc,bkey);return last_program_;
    }
    GLuint program_for(const ProgramKey& key,unsigned afunc,std::uint32_t bkey){
        auto cached=program_keys_.find(key);if(cached!=program_keys_.end())return cached->second;
        auto source=shader_source(afunc);
        if(gpu_experiment()&2u)source="float4 main(float4 d0:COLOR0):COLOR{return d0;}\n";
        const auto vertex_source=native_vertices_?active_vertex_->source:std::string(GpuPassthroughVertex);
        const auto cache_source=vertex_source+source+"#B"+std::to_string(bkey);
        auto found=programs_.find(cache_source);
        if(found!=programs_.end()){program_keys_.emplace(key,found->second);return found->second;}
        SavedPipeline made{native_vertices_,0u,bkey,vertex_source,source};
        for(unsigned i=0;i<6;++i){const auto* t=object(textures[i]);if(t&&t->texture.cube)made.cubes|=1u<<i;}
        // The first pipeline of the 3D scene comes while a menu loads.
        static bool warmed=false;
        if(native_vertices_&&!warmed&&!gpu_experiment()){
            warmed=true;build_saved_pipelines();
            found=programs_.find(cache_source);
            if(found!=programs_.end()){program_keys_.emplace(key,found->second);return found->second;}
        }
        const auto p=build_pipeline(made);program_keys_.emplace(key,p);
        if(!gpu_experiment())pipeline_file().add(made);
        sceClibPrintf("OR2 GPU: compiled pixel pipeline %u\n",unsigned(programs_.size()));return p;
    }
    void build_saved_pipelines(){
        OR2_VITA_SLOW("build saved pipelines");
        unsigned built=0,failed=0;
        for(const auto& saved:pipeline_file().load()){
            if(programs_.count(pipeline_text(saved)))continue;
            // A record this build cannot use costs its pipeline, not the game.
            try{build_pipeline(saved);++built;}catch(const std::exception& e){++failed;sceClibPrintf("OR2 GPU: saved pipeline rejected: %s\n",e.what());}
        }
        sceClibPrintf("OR2 GPU: %u saved pipelines built, %u rejected\n",built,failed);
    }
    static std::string pipeline_text(const SavedPipeline& s){return s.vertex+s.fragment+"#B"+std::to_string(s.blend);}
    GLuint build_pipeline(const SavedPipeline& saved){
        OR2_VITA_SLOW("build pipeline");
        const auto& vertex_source=saved.vertex;const auto& source=saved.fragment;
        auto vs_it=vs_shaders_.find(vertex_source);
        const GLuint vs=(vs_it!=vs_shaders_.end())?vs_it->second:vs_shaders_.emplace(vertex_source,compile(GL_CG_VERTEX_SHADER_EXT,vertex_source)).first->second;
        auto ps_it=ps_shaders_.find(source);
        const GLuint ps=(ps_it!=ps_shaders_.end())?ps_it->second:ps_shaders_.emplace(source,compile(GL_CG_FRAGMENT_SHADER_EXT,source)).first->second;
        const auto p=glCreateProgram();glAttachShader(p,vs);glAttachShader(p,ps);
        const char* attrs[]{"aPos","aD0","aD1","aT0","aT1","aT2","aT3","aT4","aT5","aFog"};
        if(saved.native){for(unsigned i=0;i<16;++i){const auto name="in_reg"+std::to_string(i);glBindAttribLocation(p,i,name.c_str());}}
        else for(unsigned i=0;i<std::size(attrs);++i)glBindAttribLocation(p,i,attrs[i]);
        glLinkProgram(p);
        GLint ok=0;glGetProgramiv(p,GL_LINK_STATUS,&ok);if(!ok){char log[4096]{};glGetProgramInfoLog(p,sizeof log,nullptr,log);require(false,std::string("program link: ")+log);}
        reflect_uniforms(p,saved.cubes);
        programs_.emplace(pipeline_text(saved),p);return p;
    }
    struct FixedGl {
        GLint viewport[4],scissor[4];float depth_range[2],offset[2];
        GLenum depth_func,front,blend_func[4],blend_equation[2],stencil_func,stencil_op[3];
        GLint stencil_ref;GLuint stencil_read,stencil_write,colour_mask;
        std::uint8_t scissor_on,depth_test,depth_mask,cull_on,blend_on,stencil_on,offset_on,pad;
    };
    FixedGl fixed_{};
    void apply_state(GLuint p){
        OR2_VITA_PERF(ApplyState);
        auto& state=uniforms_of(p);
        const bool all=gl_fixed_owner!=this;
        const bool direct_back=direct_display_&&colour_target_==BackBuffer;
        const bool want_ui_rect=direct_back&&batch_rhw_&&!render[RS_STENCILENABLE];
        const std::uint8_t fmask=all?FixAll:std::uint8_t(fixed_dirty_mask_|((batch_rhw_!=last_fixed_rhw_||want_ui_rect!=last_fixed_ui_rect_)?FixViewport:0u));
        if(fmask){
            auto& o=fixed_;
            if(fmask&FixViewport){
                require(render[RS_FILLMODE]==3&&!render[RS_SCISSORTESTENABLE],"unsupported fill/scissor state");
                GLint vp[4];std::uint8_t sc_on;
                if(direct_back){
                    const float fx=want_ui_rect?float(DisplayUiX):0.f,fw=want_ui_rect?float(DisplayUiW):float(DisplayW);
                    const float sx=fw/float(back_w_),sy=float(DisplayH)/float(back_h_);
                    vp[0]=int(std::lround(fx+soft_viewport_.x*sx));
                    vp[1]=int(std::lround((float(back_h_)-soft_viewport_.y-soft_viewport_.h)*sy));
                    vp[2]=int(std::lround(soft_viewport_.w*sx));
                    vp[3]=int(std::lround(soft_viewport_.h*sy));
                    sc_on=vp[0]!=0||vp[1]!=0||vp[2]!=int(DisplayW)||vp[3]!=int(DisplayH);
                }else{
                    vp[0]=int(soft_viewport_.x);vp[1]=int(height_-soft_viewport_.y-soft_viewport_.h);
                    vp[2]=int(soft_viewport_.w);vp[3]=int(soft_viewport_.h);
                    sc_on=vp[0]!=0||vp[1]!=0||vp[2]!=int(width_)||vp[3]!=int(height_);
                }
                const float dr[2]{batch_rhw_?0:soft_viewport_.min_z,batch_rhw_?1:soft_viewport_.max_z};
                if(all||std::memcmp(vp,o.viewport,sizeof vp)!=0){glViewport(vp[0],vp[1],vp[2],vp[3]);std::memcpy(o.viewport,vp,sizeof vp);}
                if(all||std::memcmp(dr,o.depth_range,sizeof dr)!=0){glDepthRangef(dr[0],dr[1]);std::memcpy(o.depth_range,dr,sizeof dr);}
                if(all||sc_on!=o.scissor_on){enable(GL_SCISSOR_TEST,sc_on);o.scissor_on=sc_on;}
                if(sc_on&&(all||std::memcmp(vp,o.scissor,sizeof vp)!=0)){glScissor(vp[0],vp[1],vp[2],vp[3]);std::memcpy(o.scissor,vp,sizeof vp);}
                last_fixed_rhw_=batch_rhw_;last_fixed_ui_rect_=want_ui_rect;
            }
            if(fmask&FixDepth){
                const std::uint8_t dt=render[RS_ZENABLE]!=0,dm=render[RS_ZWRITEENABLE]!=0;
                const GLenum df=compare(render[RS_ZFUNC]);
                if(all||dt!=o.depth_test){enable(GL_DEPTH_TEST,dt);o.depth_test=dt;}
                if(all||dm!=o.depth_mask){glDepthMask(dm?GL_TRUE:GL_FALSE);o.depth_mask=dm;}
                if(all||df!=o.depth_func){glDepthFunc(df);o.depth_func=df;}
            }
            if(fmask&FixCull){
                const auto cull=render[RS_CULLMODE];require(cull>=1&&cull<=3,"unsupported culling");
                const std::uint8_t co=cull!=1;const GLenum fr=cull==2?GL_CCW:GL_CW;
                if(all||co!=o.cull_on){enable(GL_CULL_FACE,co);o.cull_on=co;}
                if(all||fr!=o.front){glFrontFace(fr);glCullFace(GL_BACK);o.front=fr;}
            }
            if(fmask&FixBlend){
                const std::uint8_t bo=render[RS_ALPHABLENDENABLE]!=0;
                unsigned src=render[RS_SRCBLEND],dst=render[RS_DESTBLEND];if(src==12){src=5;dst=6;}else if(src==13){src=6;dst=5;}
                const GLenum bf[4]{blend(src),blend(dst),blend(render[RS_SEPARATEALPHABLENDENABLE]?render[RS_SRCBLENDALPHA]:src),blend(render[RS_SEPARATEALPHABLENDENABLE]?render[RS_DESTBLENDALPHA]:dst)};
                const GLenum be[2]{equation(render[RS_BLENDOP]),equation(render[RS_SEPARATEALPHABLENDENABLE]?render[RS_BLENDOPALPHA]:render[RS_BLENDOP])};
                if(all||bo!=o.blend_on){enable(GL_BLEND,bo);o.blend_on=bo;}
                if(all||std::memcmp(bf,o.blend_func,sizeof bf)!=0){glBlendFuncSeparate(bf[0],bf[1],bf[2],bf[3]);std::memcpy(o.blend_func,bf,sizeof bf);}
                if(all||std::memcmp(be,o.blend_equation,sizeof be)!=0){glBlendEquationSeparate(be[0],be[1]);std::memcpy(o.blend_equation,be,sizeof be);}
            }
            if(fmask&FixColor){
                const GLuint cm=render[RS_COLORWRITEENABLE]&15;
                if(all||cm!=o.colour_mask){glColorMask(cm&1,cm&2,cm&4,cm&8);o.colour_mask=cm;}
            }
            if(fmask&FixStencil){
                const std::uint8_t so=render[RS_STENCILENABLE]!=0;
                const GLenum sf=compare(render[56]);const GLint sr=render[57]&255;const GLuint srd=render[58]&255,swr=render[59]&255;
                const GLenum sop[3]{stencil_op(render[53]),stencil_op(render[54]),stencil_op(render[55])};
                if(all||so!=o.stencil_on){enable(GL_STENCIL_TEST,so);o.stencil_on=so;}
                if(all||sf!=o.stencil_func||sr!=o.stencil_ref||srd!=o.stencil_read){glStencilFunc(sf,sr,srd);o.stencil_func=sf;o.stencil_ref=sr;o.stencil_read=srd;}
                if(all||swr!=o.stencil_write){glStencilMask(swr);o.stencil_write=swr;}
                if(all||std::memcmp(sop,o.stencil_op,sizeof sop)!=0){glStencilOp(sop[0],sop[1],sop[2]);std::memcpy(o.stencil_op,sop,sizeof sop);}
            }
            if(fmask&FixOffset){
                const float bias=d3d9::f(render[RS_DEPTHBIAS]),slope=d3d9::f(render[RS_SLOPESCALEDEPTHBIAS]);require(std::isfinite(bias)&&std::isfinite(slope),"invalid depth bias");
                const std::uint8_t oo=bias!=0||slope!=0;const float off[2]{slope,bias*16777216.f};
                if(all||oo!=o.offset_on){enable(GL_POLYGON_OFFSET_FILL,oo);o.offset_on=oo;}
                if(all||std::memcmp(off,o.offset,sizeof off)!=0){glPolygonOffset(off[0],off[1]);std::memcpy(o.offset,off,sizeof off);}
            }
            fixed_dirty_mask_=0;gl_fixed_owner=this;
        }
        // Uploads can bind textures on the active unit. Complete all uploads
        // before assigning any draw-time texture units.
        {OR2_VITA_PERF(Textures);
        const std::uint8_t active=state.active_stages;
        std::uint8_t todo=(draw_caches&&gl_tex_owner==this&&p==last_tex_prog_)?std::uint8_t(tex_dirty_mask_&active):active;
        if(todo){
            // Fast path: check if any needed stage requires initial upload (rare after loading).
            bool any_upload=false;
            for(unsigned m=todo;m;m&=m-1u){
                const unsigned i=unsigned(__builtin_ctz(m));
                const auto h=textures[i];
                if(h&&!(h<textures_gpu_.size()&&textures_gpu_[h].valid)&&object(h)){upload(h);any_upload=true;}
            }
            if(any_upload&&todo!=active){
                todo=active;
                for(unsigned m=todo;m;m&=m-1u){
                    const unsigned i=unsigned(__builtin_ctz(m));
                    const auto h=textures[i];
                    if(h&&!(h<textures_gpu_.size()&&textures_gpu_[h].valid)&&object(h))upload(h);
                }
            }
            for(unsigned m=todo;m;m&=m-1u){
                const unsigned i=unsigned(__builtin_ctz(m));
                const auto h=textures[i];
                if(!h||h>=textures_gpu_.size()||!textures_gpu_[h].valid)continue;
                unsigned unit=unsigned(state.stage_unit_base[i]);
                auto& t=textures_gpu_[h];
                auto& cs=cached_samplers_[i];
                if(!cs.valid){
                    const auto& s=sampler[i];
                    auto wrap=[](unsigned n){switch(n){case 1:return GL_REPEAT;case 2:return GL_MIRRORED_REPEAT;case 3:return GL_CLAMP_TO_EDGE;case 5:return GL_MIRROR_CLAMP_EXT;default:throw std::runtime_error("Vita GPU unsupported texture address "+std::to_string(n));}};
                    const bool linear=s[SAMP_MINFILTER]>=2;const unsigned mip=s[SAMP_MIPFILTER];require(s[SAMP_MAGFILTER]>=1&&s[SAMP_MAGFILTER]<=3&&s[SAMP_MINFILTER]>=1&&s[SAMP_MINFILTER]<=3&&mip<=2,"unsupported texture filter");
                    const float bias=d3d9::f(s[SAMP_MIPMAPLODBIAS]);const bool force_base=std::isnan(bias);
                    if(force_base&&!reported_nan_lod_){sceClibPrintf("OR2 GPU: NaN D3D LOD bias; matching CPU reference base-mip/MIN filtering\n");reported_nan_lod_=true;}
                    if(!(s[SAMP_MAXMIPLEVEL]==0&&(bias==0||force_base)&&
                        ((s[SAMP_MINFILTER]!=3&&s[SAMP_MAGFILTER]!=3)||s[SAMP_MAXANISOTROPY]<=1)))require(false,
                        "unimplemented sampler: maxMip="+std::to_string(s[SAMP_MAXMIPLEVEL])+" bias="+
                        std::to_string(d3d9::f(s[SAMP_MIPMAPLODBIAS]))+" anisotropy="+std::to_string(s[SAMP_MAXANISOTROPY])+
                        " min="+std::to_string(s[SAMP_MINFILTER])+" mag="+std::to_string(s[SAMP_MAGFILTER]));
                    cs.wrap_u=wrap(s[SAMP_ADDRESSU]);cs.wrap_v=wrap(s[SAMP_ADDRESSV]);
                    cs.mag=(force_base?linear:s[SAMP_MAGFILTER]>=2)?GL_LINEAR:GL_NEAREST;
                    cs.min_single=linear?GL_LINEAR:GL_NEAREST;
                    cs.min_mip=(force_base||!mip)?cs.min_single:(mip==1?(linear?GL_LINEAR_MIPMAP_NEAREST:GL_NEAREST_MIPMAP_NEAREST):(linear?GL_LINEAR_MIPMAP_LINEAR:GL_NEAREST_MIPMAP_LINEAR));
                    cs.valid=true;
                }
                const std::array<GLint,4> wanted{cs.wrap_u,cs.wrap_v,cs.mag,t.levels==1?cs.min_single:cs.min_mip};
                const bool need_params=!t.tex_params_valid||t.tex_params!=wanted;
                // Applying sampler parameters directly to the texture avoids glBindSampler,
                // so vitaGL's draw loop skips repacking all 7 GXM texture descriptor fields per draw.
                for(unsigned f=0;f<(t.cube?6u:1u);++f){
                    if(state.textures[i][f]<0)continue;
                    require(unit<16,"pixel program exceeds 16 native texture units");
                    bind_tex_unit(unit,t.names[f]);
                    if(need_params){
                        if(gl_active_unit!=int(unit)){glActiveTexture(GL_TEXTURE0+unit);gl_active_unit=int(unit);}
                        if(!t.tex_params_valid||t.tex_params[0]!=wanted[0]){glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,wanted[0]);++param_writes_;}else ++param_reuses_;
                        if(!t.tex_params_valid||t.tex_params[1]!=wanted[1]){glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,wanted[1]);++param_writes_;}else ++param_reuses_;
                        if(!t.tex_params_valid||t.tex_params[2]!=wanted[2]){glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,wanted[2]);++param_writes_;}else ++param_reuses_;
                        if(!t.tex_params_valid||t.tex_params[3]!=wanted[3]){glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,wanted[3]);++param_writes_;}else ++param_reuses_;
                    }else param_reuses_+=4;
                    ++unit;
                }
                if(need_params){t.tex_params=wanted;t.tex_params_valid=true;}
            }
            gl_tex_owner=this;last_tex_prog_=p;tex_dirty_mask_&=std::uint8_t(~todo);
        }}
        unsigned u_mask=0;
        if(!draw_caches){
            u_mask=~0u;
        }else if(p==last_ps_u_prog_){
            u_mask=ps_u_dirty_;
        }else{
            for(unsigned s=0;s<8;++s)if(state.locations[s]>=0&&state.ps_u_gen[s]!=ps_u_gen_[s])u_mask|=1u<<s;
        }
        if(u_mask){
            auto uniform=[&](UniformSlot slot,const float* data,unsigned count){write_uniform(state,slot,data,count);state.ps_u_gen[slot]=ps_u_gen_[slot];};
            if((u_mask&(1u<<PixelConstants))&&state.locations[PixelConstants]>=0)uniform(PixelConstants,ps_constants[0].data(),8);
            if((u_mask&(1u<<TextureFactor))&&state.locations[TextureFactor]>=0){const auto tf=colour(render[RS_TEXTUREFACTOR]);uniform(TextureFactor,tf.data(),1);}
            if((u_mask&((1u<<Bump)|(1u<<Luminance)))&&(state.locations[Bump]>=0||state.locations[Luminance]>=0)){
                float b[8][4]{},l[8][4]{};
                for(unsigned i=0;i<8;++i){for(unsigned j=0;j<4;++j)b[i][j]=d3d9::f(stage[i][7+j]);l[i][0]=d3d9::f(stage[i][22]);l[i][1]=d3d9::f(stage[i][23]);}
                uniform(Bump,b[0],8);uniform(Luminance,l[0],8);
            }
            if((u_mask&(1u<<Konst))&&state.locations[Konst]>=0){
                float k[4][4]{};for(unsigned i=0;i<4;++i){const auto c=colour(stage[i][32]);std::copy(c.begin(),c.end(),k[i]);}
                uniform(Konst,k[0],4);
            }
            if((u_mask&(1u<<FogColour))&&state.locations[FogColour]>=0){auto fog=colour(render[RS_FOGCOLOR]);fog[3]=d3d9::f(render[RS_FOGSTART]);uniform(FogColour,fog.data(),1);}
            if((u_mask&(1u<<FogParams))&&state.locations[FogParams]>=0){const float params[]{float(render[RS_FOGENABLE]),float(render[RS_FOGTABLEMODE]),d3d9::f(render[RS_FOGDENSITY]),d3d9::f(render[RS_FOGEND])};uniform(FogParams,params,1);}
            if((u_mask&(1u<<AlphaTest))&&state.locations[AlphaTest]>=0){
                const float ref=float(render[RS_ALPHAREF]&255);
                const float alpha[]{float(render[RS_ALPHATESTENABLE]),ref,(ref-0.5f)*(1.f/255.f),(ref+0.5f)*(1.f/255.f)};uniform(AlphaTest,alpha,1);
            }
        }
        last_ps_u_prog_=p;ps_u_dirty_=0;
    }
    void flush(){
        if(batch_.empty())return;
        bind_target();const auto p=program();bind_draw_program(p);apply_state(p);
#ifdef OR2_VITA_GPU_DIAGNOSTICS
        gxm_frame_event("logical_draw target=%08X depth=%08X size=%ux%u rhw=%u ps=%u gl_program=%u count=%u tex0=%u z=%u/%u/%u blend=%u/%u/%u alpha=%u/%u/%u p0=%.9g,%.9g,%.9g,%.9g",colour_target_,depth_target_,width_,height_,batch_rhw_,pixel_shader,p,unsigned(batch_.size()),textures[0],render[RS_ZENABLE],render[RS_ZWRITEENABLE],render[RS_ZFUNC],render[RS_ALPHABLENDENABLE],render[RS_SRCBLEND],render[RS_DESTBLEND],render[RS_ALPHATESTENABLE],render[RS_ALPHAREF],render[RS_ALPHAFUNC],double(batch_[0].pos[0]),double(batch_[0].pos[1]),double(batch_[0].pos[2]),double(batch_[0].pos[3]));
        unsigned gxm_trace_index=0;
        if(gpu_frames_>=900&&(diagnostic_draws_<48||(batch_rhw_&&diagnostic_sprites_<24))){
            if(batch_rhw_){++diagnostic_sprites_;gxm_trace_index=diagnostic_sprites_;}
            else gxm_trace_index=100+diagnostic_draws_;
            sceClibPrintf("OR2 GPU STATE %u rhw=%u ps=%u n=%u z=%u/%u/%u cull=%u blend=%u/%u/%u alpha=%u/%u/%u tex=%u tss=%u/%u/%u/%u/%u/%u\n",
                diagnostic_draws_++,batch_rhw_,pixel_shader,unsigned(batch_.size()),render[RS_ZENABLE],render[RS_ZWRITEENABLE],render[RS_ZFUNC],render[RS_CULLMODE],
                render[RS_ALPHABLENDENABLE],render[RS_SRCBLEND],render[RS_DESTBLEND],render[RS_ALPHATESTENABLE],render[RS_ALPHAREF],render[RS_ALPHAFUNC],textures[0],
                stage[0][1],stage[0][2],stage[0][3],stage[0][4],stage[0][5],stage[0][6]);
            if(batch_rhw_&&!pixel_shader){
                char path[128];std::snprintf(path,sizeof path,"ux0:data/outrun2-vita/state/gpu-hud-draw-%02u.txt",diagnostic_sprites_);
                if(auto* out=std::fopen(path,"w")){
                    std::fprintf(out,"OR2HUD1 %u %u %u\n",textures[0],unsigned(batch_.size()),unsigned(sizeof(Vertex)/sizeof(float)));
                    const float vp[]{soft_viewport_.x,soft_viewport_.y,soft_viewport_.w,soft_viewport_.h,soft_viewport_.min_z,soft_viewport_.max_z};
                    for(float v:vp){std::fprintf(out,"%.9g ",double(v));}std::fprintf(out,"\n");
                    for(auto v:render){std::fprintf(out,"%u ",v);}std::fprintf(out,"\n");
                    for(const auto& row:stage){for(auto v:row)std::fprintf(out,"%u ",v);}std::fprintf(out,"\n");
                    for(const auto& row:sampler){for(auto v:row)std::fprintf(out,"%u ",v);}std::fprintf(out,"\n");
                    for(const auto& v:batch_){float f[sizeof(Vertex)/sizeof(float)];std::memcpy(f,&v,sizeof v);for(float x:f)std::fprintf(out,"%.9g ",double(x));std::fprintf(out,"\n");}
                    std::fclose(out);
                }
            }
            if(batch_rhw_&&textures[0]&&diagnostic_sprites_==2){
                if(auto* out=std::fopen("ux0:data/outrun2-vita/state/gpu-hud-state.txt","w")){
                    for(unsigned i=0;i<render.size();++i)std::fprintf(out,"render %u %u\n",i,render[i]);
                    for(unsigned i=0;i<stage.size();++i)for(unsigned j=0;j<stage[i].size();++j)std::fprintf(out,"stage %u %u %u\n",i,j,stage[i][j]);
                    for(unsigned i=0;i<sampler.size();++i)for(unsigned j=0;j<sampler[i].size();++j)std::fprintf(out,"sampler %u %u %u\n",i,j,sampler[i][j]);
                    std::fclose(out);
                }
                auto& texture=textures_gpu_[textures[0]];if(texture.bytes){
                    glActiveTexture(GL_TEXTURE0);glBindTexture(GL_TEXTURE_2D,texture.name);
                    const auto* bytes=static_cast<const unsigned char*>(vglGetTexDataPointer(GL_TEXTURE_2D));require(bytes,"diagnostic texture pointer");
                    unsigned hash=2166136261u;for(unsigned i=0;i<texture.bytes;++i)hash=(hash^bytes[i])*16777619u;
                    sceClibPrintf("OR2 GPU TEXTURE INTEGRITY handle=%u bytes=%u initial=%08X current=%08X\n",textures[0],texture.bytes,texture.hash,hash);
                    if(auto* out=std::fopen("ux0:data/outrun2-vita/state/gpu-hud-native.bin","wb")){std::fwrite(bytes,1,texture.bytes,out);std::fclose(out);}
                }
                const auto source=shader_source(pixel_alpha_func());if(auto* out=std::fopen("ux0:data/outrun2-vita/state/gpu-hud-textured.cg","w")){std::fwrite(source.data(),1,source.size(),out);std::fclose(out);}
            }
            const auto* texture=object(textures[0]);if(texture)sceClibPrintf("OR2 GPU TEX %u %ux%u format=%u mip=%u min=%u mag=%u a=%f GL_BLEND=%u\n",textures[0],texture->texture.width,texture->texture.height,unsigned(texture->texture.format),sampler[0][SAMP_MIPFILTER],sampler[0][SAMP_MINFILTER],sampler[0][SAMP_MAGFILTER],batch_[0].d[0].w,glIsEnabled(GL_BLEND));
            if(diagnostic_draws_==1||diagnostic_sprites_==1){
                const auto source=shader_source(pixel_alpha_func());const char* path=batch_rhw_?"ux0:data/outrun2-vita/state/gpu-hud.cg":"ux0:data/outrun2-vita/state/gpu-course.cg";
                if(auto* out=std::fopen(path,"w")){std::fwrite(source.data(),1,source.size(),out);std::fclose(out);}
            }
        }
#endif
        gl_streams_owner=nullptr;
        bind_vao(0);bind_array_buf(vertex_arena_);bind_elem_buf(0);
        // Bounded native storage replaces per-draw client-array copies. A
        // fragment notification protects reuse; active work retains the drain.
        // Split on triangles and respect GXM's 16-bit sequential index range.
        constexpr std::size_t chunk_vertices=std::min<std::size_t>(65535,VertexArenaBytes/sizeof(Vertex))/3*3;
        for(std::size_t first=0;first<batch_.size();){
            const auto count=std::min(chunk_vertices,batch_.size()-first),bytes=count*sizeof(Vertex);
            const auto at=reserve_arena(bytes,sizeof(Vertex),p);
            auto* mapped=glMapBufferRange(GL_ARRAY_BUFFER,at,bytes,GL_MAP_WRITE_BIT|GL_MAP_UNSYNCHRONIZED_BIT);
            require(mapped!=nullptr,"vertex arena mapping");std::memcpy(mapped,batch_.data()+first,bytes);
            require(glUnmapBuffer(GL_ARRAY_BUFFER)==GL_TRUE,"vertex arena unmapping");
            // GXM attribute offsets are 16-bit. Keep them relative to a
            // vertex; glDrawArrays(first) advances the native stream base.
            retire_attribs(0x3ffu);
            for(unsigned i=0;i<10;++i){enable_attrib(i);const auto offset=i==9?offsetof(Vertex,fog):i*16;
                glVertexAttribPointer(i,i==9?1:4,GL_FLOAT,GL_FALSE,sizeof(Vertex),reinterpret_cast<const void*>(offset));}
#ifdef OR2_VITA_GPU_DIAGNOSTICS
            set_gxm_draw_trace(gxm_trace_index);
#endif
            forget_draw_contents();glDrawArrays(GL_TRIANGLES,at/sizeof(Vertex),count);commit_arena();
#ifdef OR2_VITA_GPU_DIAGNOSTICS
            set_gxm_draw_trace(0);
#endif
            check_gl("draw");++gpu_draws_;first+=count;
        }
        batch_.clear();
    }
};
}
std::unique_ptr<platform::PcSoftD3D9Device> make_vitagl_device(std::uint32_t w,std::uint32_t h){return std::make_unique<Device>(w,h);}
bool finish_vitagl_session(std::string& error){
    if(!initialized)return true;
    try{const auto pending_error=glGetError();glFinish();const auto drain_error=glGetError();
        if(gxm_context){const int end=sceGxmEndScene(gxm_context,nullptr,nullptr);
            require(end>=0||end==static_cast<int>(SCE_GXM_ERROR_NOT_WITHIN_SCENE),"ending final GXM scene "+std::to_string(end));
            sceGxmFinish(gxm_context);
            const int destroy=sceGxmDestroyContext(gxm_context);require(destroy>=0,"destroying GXM context "+std::to_string(destroy));gxm_context=nullptr;}
        const int queue=sceGxmDisplayQueueFinish();require(queue>=0,"display queue drain "+std::to_string(queue));
        const int terminate=sceGxmTerminate();require(terminate>=0,"GXM termination "+std::to_string(terminate));
        initialized=false;
        require(pending_error==GL_NO_ERROR&&drain_error==GL_NO_ERROR,"final GPU GL errors "+std::to_string(pending_error)+"/"+std::to_string(drain_error));return true;
    }catch(const std::exception& e){error=e.what();return false;}
}
bool VitaGpuFrameSink::present(const RgbaFrame&,std::string& error){error="CPU scanout is forbidden on the GPU sink";return false;}
bool swap_vitagl_buffers(std::string& error){
    try{check_gl("before swap");
        {OR2_VITA_PERF(Present);vglSwapBuffers(GL_FALSE);}
        check_gl("swap");
#ifdef OR2_VITA_GPU_DIAGNOSTICS
        end_gxm_frame_trace();
#endif
        return true;}
    catch(const std::exception& e){error=e.what();return false;}
}
#ifdef OR2_VITA_PGO_DUMP_FRAME
unsigned write_pgo_counters(unsigned* failures);
#endif
bool VitaGpuFrameSink::present_accelerated(std::string& error){
    // The route can run without input (autoplay, attract, measurements): keep
    // the console from suspending and the screen from dimming while it presents.
    static unsigned power_presents=0;
    if((power_presents++&63u)==0u){
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND);
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_OLED_DIMMING);
    }
#ifdef OR2_VITA_LIBPERF
    perf::frame(); // the game thread's frame
#endif
#ifdef OR2_VITA_PGO_DUMP_FRAME
    // Profile-generating builds write their counters once, mid-race.
    static unsigned presents=0;
    if(++presents==OR2_VITA_PGO_DUMP_FRAME){
        unsigned failures=0;const auto units=write_pgo_counters(&failures);
        sceClibPrintf("OR2 PGO counters of %u units written at present %u, %u failed\n",units,presents,failures);
        if(auto* log=std::fopen("ux0:data/outrun2-vita/pgo/written.txt","w")){std::fprintf(log,"%u units, %u failed, present %u\n",units,failures,presents);std::fclose(log);}
    }
#endif
    // With a render thread the swap follows the frame's queued commands there.
    if(render_thread_active())return render_thread_present(error);
    return swap_vitagl_buffers(error);
}
}
