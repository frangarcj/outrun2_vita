#pragma once
#include <string>
// The passthrough shader preserves clip W, perspective varyings and the D3D
// vertex-fog value. Six texture coordinates cover the retained PS1.1/1.4 set.
// GPU vertex programs clip D3D near/far (z>=0, w-z>=0) with GXM hardware clip
// planes (CLP0/CLP1), so no fragment program carries a clipping discard. The
// D3D alpha function and fog mode select code at compile time (OR2_ALPHA_FUNC,
// OR2_FOG_MODE); their reference and fog values stay uniforms. Runtime
// branches on those uniforms cost ~5x the instructions of a pipeline on SGX,
// and any discard makes a draw punch-through, defeating hidden surfaces.
namespace outrun::vita {
inline constexpr const char* GpuPassthroughVertex=R"CG(
void main(float4 aPos,float4 aD0,float4 aD1,
 float4 aT0,float4 aT1,float4 aT2,float4 aT3,float4 aT4,float4 aT5,float aFog,
 out float4 pos:POSITION,out float4 d0:COLOR0,out float4 d1:COLOR1,
 out float4 t0:TEXCOORD0,out float4 t1:TEXCOORD1,out float4 t2:TEXCOORD2,
 out float4 t3:TEXCOORD3,out float4 t4:TEXCOORD4,out float4 t5:TEXCOORD5,
 out float fog:TEXCOORD6,out float distance:TEXCOORD7) {
 pos=aPos;d0=aD0;d1=aD1;t0=aT0;t1=aT1;t2=aT2;t3=aT3;t4=aT4;t5=aT5;fog=aFog;distance=aPos.w;
})CG";
inline constexpr const char* GpuPixelCommon=R"CG(
uniform float4 PC[8],bump[8],lum[8],konst[4],tfactor,fogColour,fogParams,alphaTest;
static float4 R[6],T[8],TC[8],VC[2];
static float M3[4];
static float4 diffuse,specular,current,temp,texel;
float4 greaterThan(float4 a,float4 b){return float4(a.x>b.x?1:0,a.y>b.y?1:0,a.z>b.z?1:0,a.w>b.w?1:0);}
float4 sample_bump(int n,float4 tc,float4 t){
 float4 m=bump[n];float2 uv=tc.xy+float2(m.x*t.x+m.z*t.y,m.y*t.x+m.w*t.y);
 float4 c=sample_stage(n,float4(uv,0,1));c.rgb*=clamp(t.z*lum[n].x+lum[n].y,0.0,1.0);return c;
}
float4 sample_vspec(int n,float3 normal,float3 eye){return sample_stage(n,float4(2.0*normal*dot(normal,eye)/dot(normal,normal)-eye,1));}
float4 sample_vspec(int n,float a,float b,float c,float4 eye){return sample_vspec(n,float3(a,b,c),eye.xyz);}
float4 ffp_arg(int a,int s){
 float4 r=current;
 int k=a&15;if(k==0)r=diffuse;else if(k==2)r=texel;else if(k==3)r=tfactor;
 else if(k==4)r=specular;else if(k==5)r=temp;else if(k==6)r=konst[s];
 if((a&16)!=0)r=1.0-r;if((a&32)!=0)r=r.wwww;return r;
}
float4 ffp_op(int op,float4 a,float4 b,float4 c){
 if(op==2)return b;if(op==3)return c;if(op==4)return b*c;if(op==5)return b*c*2;if(op==6)return b*c*4;
 if(op==7)return b+c;if(op==8)return b+c-0.5;if(op==9)return (b+c-0.5)*2;if(op==10)return b-c;
 if(op==11)return b+c-b*c;if(op==12)return lerp(c,b,diffuse.w);if(op==13)return lerp(c,b,texel.w);
 if(op==14)return lerp(c,b,tfactor.w);if(op==15)return b+c*(1-texel.w);if(op==16)return lerp(c,b,current.w);
 if(op==18)return b+b.wwww*c;if(op==19)return b*c+b.wwww;if(op==20)return b+(1-b.wwww)*c;
 if(op==21)return (1-b)*c+b.wwww;if(op==24)return float4(4*dot(b.xyz-0.5,c.xyz-0.5));
 if(op==25)return a+b*c;if(op==26)return a*b+(1-a)*c;return float4(0,0,0,0);
}
float4 finish_pixel(float4 c,float fog,float distance){
 c=clamp(c,0.0,1.0);
#if OR2_ALPHA_FUNC==1
 discard;
#elif OR2_ALPHA_FUNC>=2&&OR2_ALPHA_FUNC<=7
 {float a=floor(c.a*255+0.5),r=alphaTest.y;
#if OR2_ALPHA_FUNC==2
 if(!(a<r))discard;
#elif OR2_ALPHA_FUNC==3
 if(!(a==r))discard;
#elif OR2_ALPHA_FUNC==4
 if(!(a<=r))discard;
#elif OR2_ALPHA_FUNC==5
 if(!(a>r))discard;
#elif OR2_ALPHA_FUNC==6
 if(!(a!=r))discard;
#else
 if(!(a>=r))discard;
#endif
 }
#endif
#if OR2_FOG_MODE>=0
 {float k=fog;
#if OR2_FOG_MODE==1
 k=exp(-fogParams.z*distance);
#elif OR2_FOG_MODE==2
 float d=fogParams.z*distance;k=exp(-d*d);
#elif OR2_FOG_MODE==3
 k=(fogParams.w-distance)/(fogParams.w-fogColour.w);
#endif
 c.rgb=lerp(fogColour.rgb,c.rgb,clamp(k,0.0,1.0));}
#endif
 return c;
}
)CG";
inline constexpr const char* GpuPixelEntry=R"CG(
float4 main(float4 d0:COLOR0,float4 d1:COLOR1,
 float4 t0:TEXCOORD0,float4 t1:TEXCOORD1,float4 t2:TEXCOORD2,float4 t3:TEXCOORD3,
 float4 t4:TEXCOORD4,float4 t5:TEXCOORD5,float fog:TEXCOORD6,float distance:TEXCOORD7):COLOR {
 VC[0]=d0;VC[1]=d1;TC[0]=t0;TC[1]=t1;TC[2]=t2;TC[3]=t3;TC[4]=t4;TC[5]=t5;
 R[0]=float4(0,0,0,0);T[0]=float4(0,0,0,0);
 R[1]=float4(0,0,0,0);T[1]=float4(0,0,0,0);
 R[2]=float4(0,0,0,0);T[2]=float4(0,0,0,0);
 R[3]=float4(0,0,0,0);T[3]=float4(0,0,0,0);
 R[4]=float4(0,0,0,0);T[4]=float4(0,0,0,0);
 R[5]=float4(0,0,0,0);T[5]=float4(0,0,0,0);
 M3[0]=0;M3[1]=0;M3[2]=0;M3[3]=0;
)CG";
// GXM's viewport clamps Z; GPU vertex programs clip near/far before
// rasterization, so both vertex pipelines share one pixel interface.
inline std::string gpu_pixel_entry(bool) {return GpuPixelEntry;}
// D3D alpha test: 0 when disabled or D3DCMP_ALWAYS (no discard), else the
// D3DCMP function 1..7. Fog: -1 disabled, 0 vertex fog, 1..3 table EXP/EXP2/LINEAR.
inline unsigned gpu_alpha_func(bool enabled,unsigned func){return enabled&&func>=1&&func<=7?func:0u;}
inline int gpu_fog_mode(bool enabled,unsigned table){return !enabled?-1:table>=1&&table<=3?int(table):0;}
inline std::string gpu_pixel_defines(unsigned alpha_func,int fog_mode){
    return "#define OR2_ALPHA_FUNC "+std::to_string(alpha_func)+"\n#define OR2_FOG_MODE "+std::to_string(fog_mode)+"\n";
}

}
