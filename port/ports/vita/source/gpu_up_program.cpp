#include "gpu_up_program.hpp"
#include <stdexcept>
namespace outrun::vita {
GpuUpLayout gpu_up_layout(unsigned fvf,unsigned stride){
    GpuUpLayout out;const auto pos=fvf&0x400eu;
    if((pos!=2&&pos!=4)||(fvf&0x0000b001u))throw std::runtime_error("Unsupported GPU UP FVF");
    out.rhw=pos==4;out.bytes=out.rhw?16:12;
    out.fields.push_back({0,0,std::uint8_t(out.rhw?3:2),0,0,0});
    auto field=[&](unsigned bytes,unsigned type,unsigned usage,unsigned index){
        out.fields.push_back({0,std::uint16_t(out.bytes),std::uint8_t(type),0,std::uint8_t(usage),std::uint8_t(index)});out.bytes+=bytes;
    };
    if(fvf&0x10)field(12,2,3,0);
    if(fvf&0x20)out.bytes+=4; // Point size has no effect on triangle primitives.
    if(fvf&0x40)field(4,4,10,0);
    if(fvf&0x80)field(4,4,10,1);
    const auto sets=(fvf>>8)&15;
    if(sets>8)throw std::runtime_error("GPU UP FVF exceeds eight texture coordinates");
    for(unsigned i=0;i<sets;++i){const unsigned code=(fvf>>(16+2*i))&3,n=code==0?2:code==1?3:code==2?4:1;field(4*n,n-1,5,i);}
    if(stride<out.bytes||stride>65535)throw std::runtime_error("GPU UP vertex stride outside layout/GXM bounds");
    return out;
}
GpuVertexProgram gpu_up_fixed_program(unsigned fvf){
    const auto layout=gpu_up_layout(fvf,65535);
    GpuVertexProgram out;out.inputs=1;
    out.source="uniform float4 viewport,clipFix;\nuniform float4 WVP[4];\nvoid main(float4 in_reg0,";
    const bool diffuse=(fvf&0x40)!=0,specular=(fvf&0x80)!=0;
    out.alpha_kind=diffuse?VertexAlphaKind::Unknown:VertexAlphaKind::ConstOne;
    if(diffuse){out.source+="float4 in_reg1,";out.inputs|=2;}
    if(specular){out.source+="float4 in_reg2,";out.inputs|=4;}
    const auto sets=(fvf>>8)&15;
    for(unsigned i=0;i<sets&&i<6;++i){out.source+="float4 in_reg"+std::to_string(i+3)+",";out.inputs|=1u<<(i+3);}
    out.source+=R"CG(out float4 pos:POSITION,out float4 d0:COLOR0,out float4 d1:COLOR1,
out float4 t0:TEXCOORD0,out float4 t1:TEXCOORD1,out float4 t2:TEXCOORD2,
out float4 t3:TEXCOORD3,out float4 t4:TEXCOORD4,out float4 t5:TEXCOORD5,
out float fog:TEXCOORD6,out float distance:TEXCOORD7,out float vClip[2]:CLP0){
)CG";
    if(layout.rhw)out.source+=R"CG(float w=1.0/in_reg0.w;
pos=float4((2*(in_reg0.x+0.5-viewport.x)/viewport.z-1)*w,(1-2*(in_reg0.y+0.5-viewport.y)/viewport.w)*w,(2*in_reg0.z-1)*w,w);
distance=w;vClip[0]=1;vClip[1]=1;
)CG";
    else out.source+=R"CG(float4 p=float4(in_reg0.xyz,1);
float4 q=float4(dot(p,WVP[0]),dot(p,WVP[1]),dot(p,WVP[2]),dot(p,WVP[3]));
pos=float4(q.x+clipFix.x*q.w,q.y-clipFix.y*q.w,2*q.z-q.w,q.w);distance=q.w;vClip[0]=q.z;vClip[1]=q.w-q.z;
)CG";
    out.source+=diffuse?"d0=in_reg1.bgra;\n":"d0=float4(1,1,1,1);\n";
    out.source+=specular?"d1=float4(in_reg2.bgr,0);fog=in_reg2.a;\n":"d1=float4(0,0,0,0);fog=1;\n";
    for(unsigned i=0;i<6;++i)out.source+="t"+std::to_string(i)+"="+(i<sets?"in_reg"+std::to_string(i+3):"float4(0,0,0,1)")+";\n";
    out.source+="}";return out;
}
}
