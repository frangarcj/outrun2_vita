#include "vitagl_device.hpp"
#include "gpu_scene_fixture.hpp"
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <exception>
#include <string>

extern "C" { unsigned int _newlib_heap_size_user=64u*1024u*1024u; }
namespace {
void verify_index_generation_rejection(){
#ifdef OR2_VITA_GPU_UP
    using namespace outrun::platform;
    using namespace outrun::platform::d3d9;
    auto d=outrun::vita::make_vitagl_device(64,48);
    auto* gpu=dynamic_cast<outrun::vita::HardwareScene*>(d.get());
    if(!gpu)throw std::runtime_error("Index generation test device");
    gpu->begin_gpu_frame();
    const PcShaderBlob* blob=nullptr;
    for(std::size_t i=0;i<PcShaderBlobCount;++i)if(PcShaderBlobs[i].version==0xfffe0101u&&PcShaderBlobs[i].index==71)blob=&PcShaderBlobs[i];
    if(!blob)throw std::runtime_error("Index generation test shader");
    std::vector<unsigned> tokens{0xfffe0101u};
    tokens.insert(tokens.end(),PcShaderBlobTokens+blob->token_offset,PcShaderBlobTokens+blob->token_offset+blob->token_count);tokens.push_back(0xffff);
    const auto vs=d->create_vertex_shader(tokens.data());
    struct V {float x,y,z,w;unsigned c;};const V vertices[]{{-.8f,.8f,.5f,1,0xff00ff00u},{.8f,.8f,.5f,1,0xff00ff00u},{-.8f,-.8f,.5f,1,0xff00ff00u}};
    const auto vb=d->create_vertex_buffer(sizeof vertices,0,0,0),ib=d->create_index_buffer(6,0,101,0);
    auto write=[&](unsigned h,const void* bytes,unsigned n){auto* out=d->lock(h,0,n,0);if(!out)throw std::runtime_error("Index generation test lock");std::memcpy(out,bytes,n);d->unlock(h);};
    write(vb,vertices,sizeof vertices);const std::uint16_t valid[]{0,1,2};write(ib,valid,sizeof valid);
    const PcVertexElement elements[]{{0,0,3,0,0,0},{0,16,4,0,10,0},{PcDeclEndStream,0,17,0,0,0}};
    const auto decl=d->create_vertex_declaration(elements);d->set_vertex_declaration(decl);d->set_vertex_shader(vs);d->set_stream_source(0,vb,0,sizeof(V));d->set_indices(ib);
    const float matrix[]{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1},one[]{1,1,1,1};
    d->set_vertex_shader_constant_f(64,matrix,4);d->set_vertex_shader_constant_f(10,one,1);d->set_vertex_shader_constant_f(18,one,1);
    d->set_render_state(RS_CULLMODE,CULL_NONE);d->set_render_state(RS_ZENABLE,0);d->set_texture_stage_state(0,1,2);d->set_texture_stage_state(0,2,0);d->set_texture_stage_state(0,4,2);d->set_texture_stage_state(0,5,0);
    d->clear(7,0xff000000u,1,0);
    for(unsigned repeat=0;repeat<2;++repeat)if(d->draw_indexed_primitive(4,0,0,3,0,1)!=0||!gpu->scene_error().empty())throw std::runtime_error("Valid index generation test draw failed");
    const std::uint16_t invalid[]{0,1,65535};write(ib,invalid,sizeof invalid);
    bool rejected=false;
    try{d->draw_indexed_primitive(4,0,0,3,0,1);}catch(const std::exception& e){rejected=std::string(e.what()).find("native vertex range or GXM attribute offset")!=std::string::npos;}
    if(!rejected)throw std::runtime_error("Changed index generation did not reject out-of-range vertex before submission");
    sceClibPrintf("OR2 GPU BACKEND: index generation mutation rejected before GPU submission\n");
#endif
}
}
int main(){
    int rc=0;std::string error;
    try{
        auto device=outrun::vita::make_vitagl_device(640,480);
        auto* gpu=dynamic_cast<outrun::vita::HardwareScene*>(device.get());
        if(!gpu)throw std::runtime_error("Missing hardware device");
        gpu->begin_gpu_frame();
        // Exceed the bounded vertex arena before presenting, so the fixture
        // also exercises a fenced reuse within a single native GPU frame.
        {
            using namespace outrun::platform::d3d9;
            struct V {float x,y,z,w;unsigned colour;};
            const V v[]{{0,0,.5f,1,0xffffffffu},{2,0,.5f,1,0xffffffffu},{0,2,.5f,1,0xffffffffu},{2,2,.5f,1,0xffffffffu}};
            device->set_render_state(RS_CULLMODE,CULL_NONE);device->set_render_state(RS_ZENABLE,0);device->set_fvf(0x44);
#ifdef OR2_VITA_GPU_UP
            std::vector<V> raw(4096,v[0]);for(unsigned k=0;k<raw.size();++k){raw[k].x=float(k&1u);raw[k].y=float((k>>1)&1u);}
            for(unsigned i=0;i<102;++i)device->draw_primitive_up(5,raw.size()-2,raw.data(),sizeof(V));
            // Two4MiB banks leave16368 bytes after102 batches (including
            // absolute-stride padding). Leave2168 for the stateful fixture;
            // post-fixture stress also forces repeated current-scene drains.
            device->draw_primitive_up(5,708,raw.data(),sizeof(V));
#else
            for(unsigned i=0;i<15520;++i)device->draw_primitive_up(5,2,v,sizeof(V));
#endif
            sceClibPrintf("OR2 GPU BACKEND: pre-fixture arena stress complete\n");
        }
        // Start a logical scene after prefill without swapping/resetting the
        // arena. Its first clear can now be deferred across the cube passes.
        gpu->begin_gpu_frame();
        const auto probes=outrun::vita::test::gpu_scene_fixture(*device);
        // Reuse the arena repeatedly after the fixture has drawn. Offscreen
        // vertices must not replace data still used by earlier fixture draws.
        // This requires several consecutive finish operations on the same FBO.
        {
            using namespace outrun::platform::d3d9;
            struct V {float x,y,z,w;unsigned colour;};
            const V v[]{{-10,-10,.5f,1,0xff00ffffu},{-8,-10,.5f,1,0xff00ffffu},{-10,-8,.5f,1,0xff00ffffu},{-8,-8,.5f,1,0xff00ffffu}};
            device->set_render_state(RS_CULLMODE,CULL_NONE);device->set_render_state(RS_ZENABLE,0);device->set_fvf(0x44);
#ifdef OR2_VITA_GPU_UP
            const std::vector<V> raw(4096,v[0]);
            for(unsigned i=0;i<512;++i)device->draw_primitive_up(5,raw.size()-2,raw.data(),sizeof(V));
            // Keep the original supported8MiB draw bound: a single padded
            // input larger than one bank must occupy/protect BOTH banks.
            struct Padded {V vertex;unsigned char padding[60];};
            static_assert(sizeof(Padded)==80);
            std::vector<Padded> large(65535);for(auto& item:large)item.vertex=v[0];
            device->draw_primitive_up(5,large.size()-2,large.data(),sizeof(Padded));
            device->draw_primitive_up(5,2,v,sizeof(V));
            sceClibPrintf("OR2 GPU BACKEND: large draw spanning both arena banks complete\n");
#else
            for(unsigned i=0;i<24000;++i)device->draw_primitive_up(5,2,v,sizeof(V));
#endif
            sceClibPrintf("OR2 GPU BACKEND: offscreen post-fixture arena stress complete\n");
        }
        if(!device->errors.empty())throw std::runtime_error(device->errors.front());
        outrun::vita::VitaGpuFrameSink sink;
        for(unsigned f=0;f<240;++f){
            if(!gpu->blit_gpu_frame(error)||!sink.present_accelerated(error))throw std::runtime_error(error);
            sceKernelDelayThread(16667);
        }
        sceClibPrintf("OR2 GPU BACKEND: synthetic scene complete; %u probes require external screenshot comparison; cpu_pixels=%llu\n",
            unsigned(probes.size()),static_cast<unsigned long long>(device->pixels_shaded));
        device.reset();
        verify_index_generation_rejection();
    }catch(const std::exception& e){sceClibPrintf("OR2 GPU BACKEND FAIL: %s\n",e.what());rc=2;}
    if(!outrun::vita::finish_vitagl_session(error)){sceClibPrintf("OR2 GPU BACKEND shutdown: %s\n",error.c_str());rc=3;}
    sceKernelExitProcess(rc);return rc;
}
