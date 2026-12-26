// The NEON binary32 kernels against the scalar operations they replace, bit for bit.
#include "driving/pc_f24_simd.hpp"
#include "driving/pc_x87_f24.hpp"
#include <cstdio>
#include <cstdlib>
#include <random>
using namespace outrun::driving;
namespace {
unsigned checks=0,failures=0;
void expect(bool ok,const char* what){++checks;if(!ok){++failures;if(failures<20)std::printf("FAIL %s\n",what);}}
float pick(std::mt19937& rng,bool allow_bad){
    const unsigned kind=rng()%16u;
    if(kind==0)return 0.f;
    if(kind==1)return -0.f;
    std::uint32_t exponent=97u+rng()%61u;   // 2^-30 .. 2^30
    if(kind==2)exponent=97u;
    if(kind==3)exponent=157u;
    if(allow_bad&&kind==4)exponent=rng()%2u?96u:158u;
    if(allow_bad&&kind==5)exponent=rng()%2u?0u:255u;
    const std::uint32_t u=(rng()&0x80000000u)|(exponent<<23)|(rng()&0x7fffffu);
    float f;std::memcpy(&f,&u,4);return f;
}
bool same(const float* a,const float* b,unsigned n){return std::memcmp(a,b,n*4u)==0;}
}
int main(){
#if !OR2_F24_SIMD
    std::printf("f24 simd: not built for this target (0 checks)\n");return 0;
#else
    std::mt19937 rng(20261110u);
    unsigned in_range=0,refused=0;
    for(unsigned n=0;n<400000;++n){
        const bool bad=n%8u==0;
        float a[16],b[16],expected[16],out[16];
        for(auto& v:a)v=pick(rng,false);
        for(auto& v:b)v=pick(rng,false);
        if(bad){(rng()%2u?a:b)[rng()%16u]=pick(rng,true);}
        if(n%5u==0)for(unsigned k=0;k<16;++k)if(k%5u!=0u&&rng()%2u)a[k]=0.f;   // sparse, as rotations are
        const bool range=f24_dot_range(a,16)&&f24_dot_range(b,16);
        for(unsigned e=0;e<16;++e){
            const auto& o=f24_simd::MultiplyOrder[e];const unsigned r=e&~3u,c=e&3u;
            volatile float p0=a[r+o[0]]*b[o[0]*4+c],p1=a[r+o[1]]*b[o[1]*4+c],p2=a[r+o[2]]*b[o[2]*4+c],p3=a[r+o[3]]*b[o[3]*4+c];
            volatile float s=p0+p1;s=s+p2;s=s+p3;expected[e]=s;
        }
        std::memset(out,0xa5,sizeof out);
        const bool done=f24_simd::multiply(reinterpret_cast<std::uint8_t*>(out),reinterpret_cast<const std::uint8_t*>(a),reinterpret_cast<const std::uint8_t*>(b));
        expect(done==range,"multiply accepts exactly the in-range inputs");
        if(done){++in_range;expect(same(out,expected,16),"multiply bits");}
        else{++refused;bool untouched=true;for(unsigned k=0;k<64;++k)untouched&=reinterpret_cast<std::uint8_t*>(out)[k]==0xa5;expect(untouched,"refused multiply leaves the output");}
        if(done){   // aliasing: out == a, out == b, unaligned storage
            std::uint8_t raw[3*64+3];std::uint8_t* pa=raw+1;std::uint8_t* pb=raw+1+64;
            std::memcpy(pa,a,64);std::memcpy(pb,b,64);
            expect(f24_simd::multiply(pa,pa,pb)&&std::memcmp(pa,expected,64)==0,"multiply into a");
            std::memcpy(pa,a,64);
            expect(f24_simd::multiply(pb,pa,pb)&&std::memcmp(pb,expected,64)==0,"multiply into b");
        }
        float q[4],eq[4];const float x=pick(rng,bad&&rng()%4u==0),y=pick(rng,false),z=pick(rng,false);
        const float v[3]{x,y,z};
        const bool prange=f24_dot_range(a,16)&&f24_dot_range(v,3);
        for(unsigned c=0;c<4;++c){volatile float s=x*a[c];volatile float t=y*a[4+c];s=s+t;t=z*a[8+c];s=s+t;s=s+a[12+c];eq[c]=s;}
        const bool pdone=f24_simd::transform_point(q,reinterpret_cast<const std::uint8_t*>(a),x,y,z);
        expect(pdone==prange,"transform accepts exactly the in-range inputs");
        if(pdone)expect(same(q,eq,4),"transform bits");
    }
    std::printf("f24 simd: %u checks, %u failures (%u multiplies in range, %u refused)\n",checks,failures,in_range,refused);
    return failures?1:0;
#endif
}
