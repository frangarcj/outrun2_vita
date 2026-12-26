#include "gxm_draw_trace.hpp"
#include <psp2/gxm.h>
#include <psp2/kernel/clib.h>
#include <array>
#include <cstdio>
#include <cstring>
#include <cstdarg>

namespace {
struct Program {
    const SceGxmFragmentProgram* handle{};
    const SceGxmProgram* code{};
    SceGxmBlendInfo blend{};
    bool has_blend{};
};
std::array<Program,512> programs;
struct VertexProgram {
    const SceGxmVertexProgram* handle{};
    std::array<SceGxmVertexAttribute,16> attributes{};
    std::array<SceGxmVertexStream,16> streams{};
    unsigned attribute_count{},stream_count{};
};
std::array<VertexProgram,512> vertex_programs;
const SceGxmVertexProgram* current_vertex{};
std::array<const void*,16> vertex_streams{};
std::array<float,6> viewport{};
const SceGxmFragmentProgram* current_program{};
const SceGxmContext* program_context{};
const SceGxmContext* uniform_context{};
const void* current_uniform{};
std::array<SceGxmTexture,16> textures;
std::array<bool,16> texture_known{};
unsigned trace_index{};
std::FILE* frame_log{};
unsigned frame_event_count{};
const SceGxmContext* scene_context{};
const SceGxmRenderTarget* scene_target{};
SceGxmColorSurface scene_color{};
SceGxmDepthStencilSurface scene_depth{};
bool has_scene_color{},has_scene_depth{};
void scene_event(const char* action){
    if(!frame_log)return;
    void* data=has_scene_color?sceGxmColorSurfaceGetData(&scene_color):nullptr;
    const auto format=has_scene_color?unsigned(sceGxmColorSurfaceGetFormat(&scene_color)):0;
    const auto stride=has_scene_color?sceGxmColorSurfaceGetStrideInPixels(&scene_color):0;
    outrun::vita::gxm_frame_event("%s context=%p rt=%p color=%p format=%08X stride=%u depth=%u",action,scene_context,scene_target,data,format,stride,has_scene_depth);
}
Program* find_program(const SceGxmFragmentProgram* p){
    for(auto& entry:programs)if(entry.handle==p)return &entry;
    return nullptr;
}
void capture(SceGxmContext* ctx,SceGxmPrimitiveType type,SceGxmIndexFormat format,const void* indices,unsigned count){
    if(frame_log){const auto* p=find_program(current_program);const auto* b=p&&p->has_blend?&p->blend:nullptr;
        outrun::vita::gxm_frame_event("native_draw context=%p color=%p count=%u fp=%p blend=%u/%u/%u mask=%u viewport=%.9g,%.9g,%.9g,%.9g,%.9g,%.9g",ctx,has_scene_color?sceGxmColorSurfaceGetData(&scene_color):nullptr,count,current_program,b?b->colorFunc:99,b?b->colorSrc:99,b?b->colorDst:99,b?b->colorMask:99,double(viewport[0]),double(viewport[1]),double(viewport[2]),double(viewport[3]),double(viewport[4]),double(viewport[5]));}
    if(!trace_index)return;
    char path[128];std::snprintf(path,sizeof path,"ux0:data/outrun2-vita/state/gxm-draw-%02u.txt",trace_index);
    auto* out=std::fopen(path,"w");if(!out){sceClibPrintf("OR2 GXM TRACE: cannot write draw %u\n",trace_index);return;}
    std::fprintf(out,"GXMTRACE1 context=%p primitive=%u index_format=%u count=%u\n",ctx,unsigned(type),unsigned(format),count);
    std::fprintf(out,"target context=%p rt=%p color=%p format=%08X stride=%u\n",scene_context,scene_target,has_scene_color?sceGxmColorSurfaceGetData(&scene_color):nullptr,has_scene_color?unsigned(sceGxmColorSurfaceGetFormat(&scene_color)):0,has_scene_color?sceGxmColorSurfaceGetStrideInPixels(&scene_color):0);
    std::fprintf(out,"viewport");for(float value:viewport)std::fprintf(out," %.9g",double(value));std::fprintf(out,"\n");
    const VertexProgram* vp=nullptr;for(const auto& entry:vertex_programs)if(entry.handle==current_vertex){vp=&entry;break;}
    std::fprintf(out,"vertex_program=%p registered=%u\n",current_vertex,vp!=nullptr);
    if(vp&&indices)for(unsigned i=0;i<vp->attribute_count;++i){const auto& a=vp->attributes[i];
        if(a.streamIndex>=vp->stream_count||a.streamIndex>=vertex_streams.size())continue;
        const auto stride=vp->streams[a.streamIndex].stride;const auto* data=static_cast<const unsigned char*>(vertex_streams[a.streamIndex]);
        std::fprintf(out,"attribute %u stream=%u offset=%u format=%u components=%u reg=%u stride=%u pointer=%p\n",i,a.streamIndex,a.offset,unsigned(a.format),a.componentCount,a.regIndex,stride,data);
        if(data&&a.format==SCE_GXM_ATTRIBUTE_FORMAT_F32&&a.componentCount<=4&&stride<=4096)for(unsigned j=0;j<count&&j<3;++j){
            unsigned index=0;if(format==SCE_GXM_INDEX_FORMAT_U16){unsigned short v;std::memcpy(&v,static_cast<const unsigned char*>(indices)+j*2,2);index=v;}else if(format==SCE_GXM_INDEX_FORMAT_U32)std::memcpy(&index,static_cast<const unsigned char*>(indices)+j*4,4);else continue;
            std::fprintf(out,"vertex %u attribute=%u",j,i);for(unsigned c=0;c<a.componentCount;++c){float v;std::memcpy(&v,data+std::size_t(index)*stride+a.offset+c*4,4);std::fprintf(out," %.9g",double(v));}std::fprintf(out,"\n");
        }
    }
    const auto* p=find_program(current_program);
    std::fprintf(out,"program=%p context_matches=%u registered=%u\n",current_program,program_context==ctx,p!=nullptr);
    if(p&&p->has_blend){const auto& b=p->blend;std::fprintf(out,"blend mask=%u rgb=%u/%u/%u alpha=%u/%u/%u\n",b.colorMask,b.colorFunc,b.colorSrc,b.colorDst,b.alphaFunc,b.alphaSrc,b.alphaDst);}
    if(p&&p->code){
        const auto code_size=sceGxmProgramGetSize(p->code);
        if(code_size<=65536){const auto* code=reinterpret_cast<const unsigned char*>(p->code);unsigned hash=2166136261u;
            for(unsigned i=0;i<code_size;++i)hash=(hash^code[i])*16777619u;
            std::fprintf(out,"shader bytes=%u fnv1a=%08X\n",code_size,hash);}
        const auto bytes=sceGxmProgramGetDefaultUniformBufferSize(p->code);
        std::fprintf(out,"uniform pointer=%p context_matches=%u bytes=%u\n",current_uniform,uniform_context==ctx,bytes);
        if(current_uniform&&uniform_context==ctx&&bytes<=4096){
            const auto* raw=static_cast<const unsigned char*>(current_uniform);
            for(unsigned i=0;i+4<=bytes;i+=4){unsigned word;std::memcpy(&word,raw+i,4);float value;std::memcpy(&value,&word,4);std::fprintf(out,"word %u %08X %.9g\n",i/4,word,double(value));}
        }
        const auto n=sceGxmProgramGetParameterCount(p->code);
        if(n<=256)for(unsigned i=0;i<n;++i){const auto* q=sceGxmProgramGetParameter(p->code,i);
            std::fprintf(out,"param %s category=%u type=%u components=%u array=%u resource=%u\n",sceGxmProgramParameterGetName(q),unsigned(sceGxmProgramParameterGetCategory(q)),unsigned(sceGxmProgramParameterGetType(q)),sceGxmProgramParameterGetComponentCount(q),sceGxmProgramParameterGetArraySize(q),sceGxmProgramParameterGetResourceIndex(q));}
    }
    for(unsigned i=0;i<textures.size();++i)if(texture_known[i]){unsigned words[4];static_assert(sizeof words==sizeof(SceGxmTexture));std::memcpy(words,&textures[i],sizeof words);
        std::fprintf(out,"texture %u %08X %08X %08X %08X\n",i,words[0],words[1],words[2],words[3]);
        if(i==0){const auto format=sceGxmTextureGetFormat(&textures[i]);const auto w=sceGxmTextureGetWidth(&textures[i]),h=sceGxmTextureGetHeight(&textures[i]);
            const auto* data=static_cast<const unsigned char*>(sceGxmTextureGetData(&textures[i]));
            std::fprintf(out,"texture0 data=%p format=%08X dimensions=%ux%u\n",data,unsigned(format),w,h);
            const unsigned block=format==SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR?8:(format==SCE_GXM_TEXTURE_FORMAT_UBC2_ABGR||format==SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR)?16:0;
            if(data&&block&&w<=4096&&h<=4096){const unsigned bytes=((w+3)/4)*((h+3)/4)*block;unsigned hash=2166136261u;
                for(unsigned j=0;j<bytes;++j)hash=(hash^data[j])*16777619u;
                std::fprintf(out,"texture0 compressed_bytes=%u fnv1a=%08X\n",bytes,hash);}
        }
    }
    std::fclose(out);
}
}
namespace outrun::vita {
void set_gxm_draw_trace(unsigned index){trace_index=index;}
void begin_gxm_frame_trace(){
    if(frame_log)std::fclose(frame_log);
    frame_log=std::fopen("ux0:data/outrun2-vita/state/gxm-frame-events.txt","w");frame_event_count=0;
    if(!frame_log)sceClibPrintf("OR2 GXM TRACE: cannot open frame events\n");
    scene_event("native_initial");
}
void end_gxm_frame_trace(){if(frame_log){std::fclose(frame_log);frame_log=nullptr;}}
void gxm_frame_event(const char* format,...){
    if(!frame_log)return;
    if(++frame_event_count>20000){if(frame_event_count==20001)std::fprintf(frame_log,"TRUNCATED\n");return;}
    std::fprintf(frame_log,"%u ",frame_event_count);std::va_list args;va_start(args,format);std::vfprintf(frame_log,format,args);va_end(args);std::fprintf(frame_log,"\n");
}
}
extern "C" {
int __real_sceGxmShaderPatcherCreateFragmentProgram(SceGxmShaderPatcher*,SceGxmShaderPatcherId,SceGxmOutputRegisterFormat,SceGxmMultisampleMode,const SceGxmBlendInfo*,const SceGxmProgram*,SceGxmFragmentProgram**);
void __real_sceGxmSetFragmentProgram(SceGxmContext*,const SceGxmFragmentProgram*);
int __real_sceGxmSetFragmentDefaultUniformBuffer(SceGxmContext*,const void*);
int __real_sceGxmSetFragmentTexture(SceGxmContext*,unsigned,const SceGxmTexture*);
int __real_sceGxmDraw(SceGxmContext*,SceGxmPrimitiveType,SceGxmIndexFormat,const void*,unsigned);
int __real_sceGxmShaderPatcherCreateVertexProgram(SceGxmShaderPatcher*,SceGxmShaderPatcherId,const SceGxmVertexAttribute*,unsigned,const SceGxmVertexStream*,unsigned,SceGxmVertexProgram**);
void __real_sceGxmSetVertexProgram(SceGxmContext*,const SceGxmVertexProgram*);
int __real_sceGxmSetVertexStream(SceGxmContext*,unsigned,const void*);
void __real_sceGxmSetViewport(SceGxmContext*,float,float,float,float,float,float);
int __real_sceGxmBeginScene(SceGxmContext*,unsigned,const SceGxmRenderTarget*,const SceGxmValidRegion*,SceGxmSyncObject*,SceGxmSyncObject*,const SceGxmColorSurface*,const SceGxmDepthStencilSurface*);
int __real_sceGxmEndScene(SceGxmContext*,const SceGxmNotification*,const SceGxmNotification*);
int __wrap_sceGxmShaderPatcherCreateFragmentProgram(SceGxmShaderPatcher* patcher,SceGxmShaderPatcherId id,SceGxmOutputRegisterFormat output,SceGxmMultisampleMode msaa,const SceGxmBlendInfo* blend,const SceGxmProgram* vertex,SceGxmFragmentProgram** result){
    const int rc=__real_sceGxmShaderPatcherCreateFragmentProgram(patcher,id,output,msaa,blend,vertex,result);
    if(rc>=0&&result&&*result){auto* entry=find_program(*result);if(!entry)for(auto& free:programs)if(!free.handle){entry=&free;break;}
        if(entry){entry->handle=*result;entry->code=sceGxmFragmentProgramGetProgram(*result);entry->has_blend=blend!=nullptr;if(blend)entry->blend=*blend;}
        else sceClibPrintf("OR2 GXM TRACE: fragment-program registry exhausted\n");}
    return rc;
}
void __wrap_sceGxmSetFragmentProgram(SceGxmContext* ctx,const SceGxmFragmentProgram* p){__real_sceGxmSetFragmentProgram(ctx,p);current_program=p;program_context=ctx;}
int __wrap_sceGxmSetFragmentDefaultUniformBuffer(SceGxmContext* ctx,const void* p){const int rc=__real_sceGxmSetFragmentDefaultUniformBuffer(ctx,p);if(rc>=0){current_uniform=p;uniform_context=ctx;}return rc;}
int __wrap_sceGxmSetFragmentTexture(SceGxmContext* ctx,unsigned slot,const SceGxmTexture* p){const int rc=__real_sceGxmSetFragmentTexture(ctx,slot,p);if(rc>=0&&slot<textures.size()&&p){textures[slot]=*p;texture_known[slot]=true;}return rc;}
int __wrap_sceGxmShaderPatcherCreateVertexProgram(SceGxmShaderPatcher* patcher,SceGxmShaderPatcherId id,const SceGxmVertexAttribute* attrs,unsigned attr_count,const SceGxmVertexStream* streams,unsigned stream_count,SceGxmVertexProgram** result){
    const int rc=__real_sceGxmShaderPatcherCreateVertexProgram(patcher,id,attrs,attr_count,streams,stream_count,result);
    if(rc>=0&&result&&*result&&attrs&&streams&&attr_count<=16&&stream_count<=16){VertexProgram* entry=nullptr;
        for(auto& p:vertex_programs)if(p.handle==*result){entry=&p;break;}
        if(!entry)for(auto& p:vertex_programs)if(!p.handle){entry=&p;break;}
        if(entry){entry->handle=*result;entry->attribute_count=attr_count;entry->stream_count=stream_count;std::memcpy(entry->attributes.data(),attrs,attr_count*sizeof(*attrs));std::memcpy(entry->streams.data(),streams,stream_count*sizeof(*streams));}
        else sceClibPrintf("OR2 GXM TRACE: vertex-program registry exhausted\n");
    }return rc;
}
void __wrap_sceGxmSetVertexProgram(SceGxmContext* ctx,const SceGxmVertexProgram* p){__real_sceGxmSetVertexProgram(ctx,p);current_vertex=p;}
int __wrap_sceGxmSetVertexStream(SceGxmContext* ctx,unsigned slot,const void* p){const int rc=__real_sceGxmSetVertexStream(ctx,slot,p);if(rc>=0&&slot<vertex_streams.size())vertex_streams[slot]=p;return rc;}
void __wrap_sceGxmSetViewport(SceGxmContext* ctx,float x,float sx,float y,float sy,float z,float sz){__real_sceGxmSetViewport(ctx,x,sx,y,sy,z,sz);viewport={x,sx,y,sy,z,sz};}
int __wrap_sceGxmBeginScene(SceGxmContext* ctx,unsigned flags,const SceGxmRenderTarget* rt,const SceGxmValidRegion* region,SceGxmSyncObject* vertex_sync,SceGxmSyncObject* fragment_sync,const SceGxmColorSurface* color,const SceGxmDepthStencilSurface* depth){
    const int rc=__real_sceGxmBeginScene(ctx,flags,rt,region,vertex_sync,fragment_sync,color,depth);
    if(rc>=0){scene_context=ctx;scene_target=rt;has_scene_color=color!=nullptr;has_scene_depth=depth!=nullptr;if(color)scene_color=*color;if(depth)scene_depth=*depth;scene_event("native_begin");}
    return rc;
}
int __wrap_sceGxmEndScene(SceGxmContext* ctx,const SceGxmNotification* vertex,const SceGxmNotification* fragment){
    scene_event("native_end");return __real_sceGxmEndScene(ctx,vertex,fragment);
}
int __wrap_sceGxmDraw(SceGxmContext* ctx,SceGxmPrimitiveType type,SceGxmIndexFormat format,const void* indices,unsigned count){capture(ctx,type,format,indices,count);return __real_sceGxmDraw(ctx,type,format,indices,count);}
}
