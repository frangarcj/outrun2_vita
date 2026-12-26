#include "gpu_vertex_program.hpp"
#include "gpu_up_program.hpp"
#include "gpu_shader_source.hpp"
#include <cstdio>
#include <stdexcept>
using namespace outrun;
void require(bool b,const char* text){if(!b)throw std::runtime_error(text);}
int main(){try{
    platform::PcShaderProgram p;p.version=0xfffe0101u;p.blobs={69};
    auto a=vita::gpu_vertex_program(p,0);
    require(a.constants==std::vector<unsigned>({0,10,18,64,65,66,67}),"packed constants retain sparse register numbers");
    require(a.inputs==1,"constant-colour shader only reads position");
    require(a.source.find("#define C64 Cpacked[3]")!=std::string::npos,"sparse constant map");
    require(a.source.find("float4 in_reg5,")==std::string::npos,"unused input omitted");
    p.blobs={71};auto b=vita::gpu_vertex_program(p,1u<<5);
    require(b.inputs==((1u<<0)|(1u<<5)|(1u<<7)),"position colour texcoord inputs");
    require(b.source.find("V5=in_reg5.bgra;")!=std::string::npos,"BGRA conversion occurs only at input");
    require(b.source.find("V0=in_reg0;")!=std::string::npos,"float input is not reordered");
    require(b.source.find("distance=oPos.w;vClip[0]=oPos.z;vClip[1]=oPos.w-oPos.z;")!=std::string::npos,"near/far hardware clip planes preserve clip W");
    require(b.source.find("out float vClip[2]:CLP0")!=std::string::npos,"near/far clip distances use GXM clip outputs");
    require(vita::gpu_pixel_entry(true)==vita::GpuPixelEntry&&vita::gpu_pixel_entry(false)==vita::GpuPixelEntry,"both vertex pipelines share the pixel interface");
    require(std::string(vita::GpuPixelEntry).find("discard")==std::string::npos,"pixel entry carries no clipping discard");
    require(vita::gpu_alpha_func(false,5)==0&&vita::gpu_alpha_func(true,8)==0&&vita::gpu_alpha_func(true,5)==5&&vita::gpu_alpha_func(true,1)==1,"alpha discard compiled only for a testing D3D function");
    require(vita::gpu_fog_mode(false,3)==-1&&vita::gpu_fog_mode(true,0)==0&&vita::gpu_fog_mode(true,3)==3&&vita::gpu_fog_mode(true,7)==0,"fog mode selected at compile time");
    require(vita::gpu_pixel_defines(5,3)=="#define OR2_ALPHA_FUNC 5\n#define OR2_FOG_MODE 3\n","pixel pipeline defines");
    require(vita::gpu_up_fixed_program(0x42).source.find("vClip[0]=q.z;vClip[1]=q.w-q.z;")!=std::string::npos,"XYZ immediate vertices clip near/far in hardware");
    p.blobs={69,72,69};auto c=vita::gpu_vertex_program(p,0);
    auto body=c.source.find("void f69()");require(body!=std::string::npos&&c.source.find("void f69()",body+1)==std::string::npos,"duplicate function emitted once");
    require(c.source.find("f69();\nf72();\nf69();")!=std::string::npos,"duplicate execution and original ordering retained");
    for(unsigned id=0;id<73;++id){p.blobs={id};auto all=vita::gpu_vertex_program(p,0);require(!all.source.empty(),"all pinned fragments generate");}
    bool rejected=false;p.blobs={73};try{vita::gpu_vertex_program(p,0);}catch(const std::runtime_error&){rejected=true;}require(rejected,"unknown blob fails");
    rejected=false;p.version=0xffff0101u;try{vita::gpu_vertex_program(p,0);}catch(const std::runtime_error&){rejected=true;}require(rejected,"pixel version fails");
    const auto raw=vita::gpu_up_layout(0x101d4,48);
    require(raw.rhw&&raw.bytes==48&&raw.fields.size()==5,"RHW normal diffuse specular 3D texcoord layout");
    require(raw.fields[2].offset==28&&raw.fields[3].offset==32&&raw.fields[4].offset==36,"FVF offsets preserve normal padding");
    for(unsigned bad:{0u,0x6u,0x944u,0x1044u}){rejected=false;try{vita::gpu_up_layout(bad,256);}catch(const std::runtime_error&){rejected=true;}require(rejected,"unsupported FVF fails");}
    rejected=false;try{vita::gpu_up_layout(0x144,20);}catch(const std::runtime_error&){rejected=true;}require(rejected,"short FVF stride fails");
    const auto rhw=vita::gpu_up_fixed_program(0x144),xyz=vita::gpu_up_fixed_program(0x42);
    require(rhw.source.find("1.0/in_reg0.w")!=std::string::npos&&rhw.inputs==11,"RHW position/colour/UV only");
    require(xyz.source.find("dot(p,WVP[0])")!=std::string::npos,"XYZ uses uniform matrix");
    require(rhw.source.find("d0=in_reg1.bgra")!=std::string::npos,"raw D3DCOLOR is reordered on GPU");
    std::puts("GPU vertex program: PASS; sparse constants, inputs, program order and failure checks");return 0;
}catch(const std::exception& e){std::fprintf(stderr,"FAIL: %s\n",e.what());return 1;}}
