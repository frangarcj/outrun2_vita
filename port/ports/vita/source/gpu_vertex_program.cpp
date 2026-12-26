#include "gpu_vertex_program.hpp"
#include "pc_cg_vertices.hpp"
#include <set>
#include <stdexcept>
namespace outrun::vita {
GpuVertexProgram gpu_vertex_program(const platform::PcShaderProgram& program,unsigned bgra) {
    if(program.version!=0xfffe0101u)throw std::runtime_error("GPU vertex program is not VS1.1");
    GpuVertexProgram out;std::set<unsigned> constants,emitted;
    // Track how oD0.w is produced across the blob sequence so the renderer can
    // prove when alpha test cannot discard any pixel (restoring opaque HSR).
    unsigned r89_src=0; // 1 = C18/C19 (f10), 2 = V5 (f11), 3 = unknown
    VertexAlphaKind alpha=VertexAlphaKind::Unknown;
    for(auto id:program.blobs){
        if(id>=std::size(Cg_vs))throw std::runtime_error("Unknown GPU vertex blob");
        const auto& blob=Cg_vs[id];constants.insert(blob.constants,blob.constants+blob.count);out.inputs|=blob.inputs;
        if(id==10)r89_src=1;
        else if(id==11)r89_src=2;
        else if(id==13)r89_src=3;
        else if(id>=15&&id<=18)alpha=(r89_src==1)?VertexAlphaKind::LitC18C19:(r89_src==2)?VertexAlphaKind::LitV5:VertexAlphaKind::Unknown;
        else if(id==60||id==61)alpha=VertexAlphaKind::LitC18C19NoC16;
        else if(id==63||id==66||id==70)alpha=VertexAlphaKind::ConstC18;
        else if(id==64||id==71)alpha=VertexAlphaKind::V5MulC18;
        else if(id==68||id==69)alpha=VertexAlphaKind::C18MulC10;
        else if(id==67)alpha=VertexAlphaKind::V5Direct;
        else if((id>=19&&id<=22)||id==62||id==65)alpha=VertexAlphaKind::Unknown;
    }
    out.alpha_kind=alpha;
    out.constants.assign(constants.begin(),constants.end());
    for(auto r:out.constants)if(r<256u)out.const_mask[r>>6]|=1ull<<(r&63u);
    out.source="uniform float4 clipFix;\n";
    if(!out.constants.empty())out.source+="uniform float4 Cpacked["+std::to_string(out.constants.size())+"];\n";
    for(unsigned i=0;i<out.constants.size();++i)out.source+="#define C"+std::to_string(out.constants[i])+" Cpacked["+std::to_string(i)+"]\n";
    out.source+="static float4 oPos,oFog,oPts";
    for(const auto& group:std::vector<std::pair<std::string,unsigned>>{{"R",12},{"V",16},{"oD",2},{"oT",8}})
        for(unsigned i=0;i<group.second;++i)out.source+=","+group.first+std::to_string(i);
    out.source+=";\n";
    out.source+=R"CG(
float4 lessThan(float4 a,float4 b){return float4(a.x<b.x?1:0,a.y<b.y?1:0,a.z<b.z?1:0,a.w<b.w?1:0);}
float4 greaterThanEqual(float4 a,float4 b){return float4(a.x>=b.x?1:0,a.y>=b.y?1:0,a.z>=b.z?1:0,a.w>=b.w?1:0);}
float4 d3d_rcp(float v){return float4(v==1.0?1.0:(v==0.0?1.0/abs(v):1.0/v));}
float4 d3d_rsq(float v){v=abs(v);return float4(v==1.0?1.0:(v==0.0?1.0/v:rsqrt(v)));}
float4 d3d_lit(float4 s){float4 d=float4(1,0,0,1);float p=clamp(s.w,-127.9961,127.9961);if(s.x>0){d.y=s.x;if(s.y>0)d.z=pow(s.y,p);}return d;}
float4 d3d_dst(float4 a,float4 b){return float4(1,a.y*b.y,a.z,b.w);}
)CG";
    for(auto id:program.blobs)if(emitted.insert(id).second)out.source+="void f"+std::to_string(id)+"(){\n"+Cg_vs[id].body+"}\n";
    out.source+="void main(";
    for(unsigned i=0;i<16;++i)if(out.inputs&(1u<<i))out.source+="float4 in_reg"+std::to_string(i)+",";
    out.source+=R"CG(out float4 pos:POSITION,out float4 d0:COLOR0,out float4 d1:COLOR1,
out float4 t0:TEXCOORD0,out float4 t1:TEXCOORD1,out float4 t2:TEXCOORD2,
out float4 t3:TEXCOORD3,out float4 t4:TEXCOORD4,out float4 t5:TEXCOORD5,
out float fog:TEXCOORD6,out float distance:TEXCOORD7,out float vClip[2]:CLP0){
oPos=float4(0,0,0,0);oFog=float4(1,1,1,1);oPts=float4(0,0,0,0);
)CG";
    for(const auto& group:std::vector<std::pair<std::string,unsigned>>{{"R",12},{"oD",2},{"oT",8}})
        for(unsigned i=0;i<group.second;++i)out.source+=group.first+std::to_string(i)+"=float4(0,0,0,0);\n";
    for(unsigned i=0;i<16;++i)if(out.inputs&(1u<<i))out.source+="V"+std::to_string(i)+"=in_reg"+std::to_string(i)+((bgra&(1u<<i))?".bgra;\n":";\n");
    for(auto id:program.blobs)out.source+="f"+std::to_string(id)+"();\n";
    out.source+=R"CG(pos=float4(oPos.x+clipFix.x*oPos.w,oPos.y-clipFix.y*oPos.w,2*oPos.z-oPos.w,oPos.w);
d0=clamp(oD0,0.0,1.0);d1=clamp(oD1,0.0,1.0);
t0=oT0;t1=oT1;t2=oT2;t3=oT3;t4=oT4;t5=oT5;fog=clamp(oFog.x,0.0,1.0);distance=oPos.w;vClip[0]=oPos.z;vClip[1]=oPos.w-oPos.z;
})CG";
    return out;
}
}
