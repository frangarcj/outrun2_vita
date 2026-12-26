#include "gpu_point_program.hpp"
#include <cmath>
#include <cstddef>
#include <cstring>
#include <stdexcept>
namespace outrun::vita {
GpuPointConfig gpu_point_config(const std::array<std::uint32_t,256>& r){
    auto f=[&](unsigned at){float v;std::memcpy(&v,&r[at],4);return v;};
    GpuPointConfig out{{f(154),f(155),f(166),r[157]?1.f:0.f},{f(158),f(159),f(160),r[156]?1.f:0.f}};
    for(auto v:out.size)if(!std::isfinite(v))throw std::runtime_error("Non-finite point size state");
    for(auto v:out.scale)if(!std::isfinite(v))throw std::runtime_error("Non-finite point scale state");
    if(out.size[0]<0||out.size[1]<0||out.size[2]<out.size[1]||out.size[2]<=0||out.size[2]>4096)
        throw std::runtime_error("Unsupported point size range; explicit positive maximum required");
    for(unsigned i=0;i<3;++i)if(out.scale[i]<0)throw std::runtime_error("Negative point attenuation");
    return out;
}
std::vector<GpuPointInput> gpu_point_inputs(unsigned count,const void* data,unsigned stride){
    static_assert(sizeof(GpuPointInput)==24,"Point input layout");
    static_assert(offsetof(GpuPointInput,colour)==12&&offsetof(GpuPointInput,corner)==16,"Point attribute offsets");
    if(!count)return {};
    if(!data||stride<16||stride>65535||std::uint64_t(count)*6>65535||std::uint64_t(count)*stride>8u*1024u*1024u)
        throw std::runtime_error("Point sprite input exceeds bounded layout/arena");
    std::vector<GpuPointInput> out(std::size_t(count)*6);
    constexpr float corner[6][2]{{0,0},{1,0},{0,1},{0,1},{1,0},{1,1}};
    const auto* bytes=static_cast<const unsigned char*>(data);
    for(unsigned i=0;i<count;++i){
        float xyz[3];std::memcpy(xyz,bytes+std::size_t(i)*stride,12);
        for(auto v:xyz)if(!std::isfinite(v))throw std::runtime_error("Non-finite point position");
        for(unsigned k=0;k<6;++k){auto& v=out[std::size_t(i)*6+k];std::memcpy(&v,bytes+std::size_t(i)*stride,16);std::memcpy(v.corner,corner[k],8);}
    }
    return out;
}
GpuVertexProgram gpu_point_program(){
    GpuVertexProgram out;out.inputs=7;
    out.source=R"CG(
uniform float4 viewport,clipFix,pointParams,pointScale;
uniform float4 WVP[4],WV[4];
void main(float4 in_reg0,float4 in_reg1,float4 in_reg2,
 out float4 pos:POSITION,out float4 d0:COLOR0,out float4 d1:COLOR1,
 out float4 t0:TEXCOORD0,out float4 t1:TEXCOORD1,out float4 t2:TEXCOORD2,
 out float4 t3:TEXCOORD3,out float4 t4:TEXCOORD4,out float4 t5:TEXCOORD5,
 out float fog:TEXCOORD6,out float distance:TEXCOORD7,out float vClip[2]:CLP0){
 float4 p=float4(in_reg0.xyz,1);
 float4 q=float4(dot(p,WVP[0]),dot(p,WVP[1]),dot(p,WVP[2]),dot(p,WVP[3]));
 float4 eye=float4(dot(p,WV[0]),dot(p,WV[1]),dot(p,WV[2]),dot(p,WV[3]));
 float size=pointParams.x;
 if(pointParams.w!=0){float de=length(eye.xyz);float denominator=pointScale.x+pointScale.y*de+pointScale.z*de*de;
  size=denominator>0?viewport.w*size/sqrt(denominator):pointParams.z;}
 size=clamp(size,pointParams.y,pointParams.z);
 float2 corner=in_reg2.xy;
 pos=float4(q.x+((2*corner.x-1)*size/viewport.z+clipFix.x)*q.w,
            q.y+((1-2*corner.y)*size/viewport.w-clipFix.y)*q.w,2*q.z-q.w,q.w);
 distance=q.w;vClip[0]=q.z;vClip[1]=q.w-q.z;
 // Depth and nonpositive-W rejection are by centre. XY clips the expanded
 // quadrilateral, allowing partially visible sprites with offscreen centres.
 if(!(q.w>0)){pos=float4(2,2,2,1);vClip[0]=-1;}
 d0=in_reg1.bgra;d1=float4(0,0,0,0);fog=1;
 float4 uv=pointScale.w!=0?float4(corner,0,1):float4(0,0,0,1);
 t0=uv;t1=uv;t2=uv;t3=uv;t4=uv;t5=uv;
})CG";
    return out;
}
}
