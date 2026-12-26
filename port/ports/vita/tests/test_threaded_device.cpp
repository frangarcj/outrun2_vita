// Resources of a threaded device are named before they exist: handles,
// contents, order, texture sizes and errors against the CPU reference device.
#include "threaded_device.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
using namespace outrun;
namespace {
unsigned checks=0;
void check(bool ok,const char* what){++checks;if(!ok){std::fprintf(stderr,"FAILED: %s\n",what);std::exit(1);}}
std::uint8_t pattern(std::uint32_t buffer,std::uint32_t at){return std::uint8_t(buffer*131u+at*7u+(at>>8));}
// A DXT1 file with every level of a w x h texture.
std::vector<std::uint8_t> dds(std::uint32_t w,std::uint32_t h,std::uint32_t levels){
    std::vector<std::uint8_t> f(128);
    auto put=[&](std::size_t at,std::uint32_t v){std::memcpy(f.data()+at,&v,4);};
    put(0,0x20534444u);put(4,124);put(8,0xa1007u);put(12,h);put(16,w);put(20,std::max(1u,(w+3)/4)*std::max(1u,(h+3)/4)*8);put(28,levels);
    put(76,32);put(80,4);put(84,0x31545844u);put(108,0x401008u);
    for(std::uint32_t l=0;l<levels;++l)f.resize(f.size()+std::max(1u,((w>>l)+3)/4)*std::max(1u,((h>>l)+3)/4)*8,std::uint8_t(l+1));
    return f;
}
platform::PcTextureFileRequest request(const std::vector<std::uint8_t>& f){platform::PcTextureFileRequest q;q.data=f.data();q.size=std::uint32_t(f.size());return q;}
void run(unsigned stages){
    auto device=vita::make_threaded_device(vita::make_reference_scene_device,64,48,stages);
    auto& d=*device;std::string error;
    // More buffers than a block of reserved handles, and more bytes than the queue holds.
    std::vector<std::uint32_t> handles,sizes;
    for(std::uint32_t i=0;i<5000;++i){
        const std::uint32_t size=i%500==0?700u*1024u:64u+i%512u;
        const auto h=i&1?d.create_index_buffer(size,0,0x65,1):d.create_vertex_buffer(size,0,0,1);
        check(h!=0,"buffer handle");check(d.buffer_size(h)==size,"buffer size");
        auto* p=d.lock(h,0,size,0);check(p!=nullptr,"lock of a buffer named before it exists");
        for(std::uint32_t k=0;k<size;++k)p[k]=pattern(i,k);
        d.unlock(h);handles.push_back(h);sizes.push_back(size);
        if(i%7==3){d.set_stream_source(0,h,0,16);d.set_stream_source(0,0,0,0);d.release(h);handles.back()=0;}
        if(i%200==199)check(vita::render_thread_present(error),error.c_str());
    }
    for(std::size_t i=1;i<handles.size();++i)for(std::size_t j=i>3?i-3:0;j<i;++j)check(!handles[i]||handles[i]!=handles[j],"distinct handles");
    for(std::uint32_t i=0;i<handles.size();i+=37)if(handles[i]){
        const auto* p=d.lock(handles[i],0,sizes[i],0);check(p!=nullptr,"lock for reading");
        bool same=true;for(std::uint32_t k=0;k<sizes[i];++k)same&=p[k]==pattern(i,k);
        check(same,"contents after the queue");d.unlock(handles[i]);
    }
    // Textures: sizes are answered from the created object; the source bytes may go at once.
    for(std::uint32_t i=0;i<40;++i){
        auto file=dds(64u>>(i%3),32,4);const auto h=d.create_texture_from_file(request(file));std::fill(file.begin(),file.end(),0xee);
        std::uint32_t w=0,t=0;check(h!=0,"texture handle");
        d.set_texture(0,h);
        check(d.texture_level_size(h,0,w,t)&&w==64u>>(i%3)&&t==32,"texture level 0");
        check(d.texture_level_size(h,2,w,t)&&w==(64u>>(i%3))>>2&&t==8,"texture level 2");
        check(!d.texture_level_size(h,9,w,t)&&!w&&!t,"no such level");
        d.set_texture(0,0);d.release(h);
    }
    std::uint32_t w=1,t=1;check(!d.texture_level_size(0x123456u,0,w,t),"unknown texture");
    // Declarations, and a shader without instructions.
    const platform::PcVertexElement elements[]{{0,0,2,0,0,0},{0,12,4,0,10,0},{platform::PcDeclEndStream,0,17,0,0,0}};
    const auto declaration=d.create_vertex_declaration(elements);platform::PcVertexElement read[8]{};
    check(declaration&&d.get_declaration(declaration,read)==3&&!std::memcmp(read,elements,sizeof elements),"declaration");
    d.set_vertex_declaration(declaration);
    const std::uint32_t tokens[]{0xfffe0101u,0xffffu};
    const auto shader=d.create_vertex_shader(tokens);check(shader&&shader!=declaration,"shader handle");d.set_vertex_shader(shader);
    // Creation from deferred work, in order with the caller's own.
    struct Out {std::uint32_t handle{};} out;auto* to=&out;
    d.defer([to](platform::PcD3D9Device& r){to->handle=r.create_vertex_buffer(32,0,0,1);auto* p=r.lock(to->handle,0,32,0);if(p)std::memset(p,0x5a,32);r.unlock(to->handle);});
    const auto after=d.create_vertex_buffer(16,0,0,1);d.drain();
    check(out.handle&&after&&out.handle!=after,"deferred creation");
    check(vita::render_thread_present(error),error.c_str());
    const auto* state=dynamic_cast<vita::SceneOutput*>(&d);check(state&&state->scene_error().empty(),"no error so far");
    // A texture that cannot be decoded is reported, not ignored.
    const std::vector<std::uint8_t> bad(200,0x11);d.create_texture_from_file(request(bad));
    bool reported=false;
    for(unsigned frame=0;frame<=stages+1&&!reported;++frame)reported=!vita::render_thread_present(error)||!state->scene_error().empty();
    check(reported,"bad texture reported within the queued frames");
}
}
int main(int argc,char** argv){
    // One process per number of stages: the workers are process-wide.
    const unsigned stages=argc>1?unsigned(std::atoi(argv[1])):1u;
    run(stages);std::string error;vita::finish_render_thread(error);
    std::printf("threaded device: stages=%u %u checks\n",stages,checks);
}
