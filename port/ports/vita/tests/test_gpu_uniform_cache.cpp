#include "gpu_uniform_cache.hpp"
#include <array>
#include <cstdio>
#include <stdexcept>
using namespace outrun::vita;
unsigned checks=0;
void check(bool value,const char* why){++checks;if(!value)throw std::runtime_error(why);}
int main(){try{
    GpuUniformSnapshot zero;float zeros[4]{};unsigned zero_calls=0;
    check(zero.write(zeros,1,[&]{++zero_calls;})&&!zero.write(zeros,1,[&]{++zero_calls;})&&zero_calls==1,"first zero payload is sent once");
    GpuUniformSnapshot a,b;unsigned calls=0;auto send=[&]{++calls;};float v[]{0,1,2,3,4,5,6,7};
    check(a.write(v,2,send)&&calls==1,"first array payload must be sent");
    check(!a.write(v,2,send)&&calls==1,"unchanged array is reused");
    check(b.write(v,2,send)&&calls==2,"programs with identical locations have independent storage");
    v[7]=8;check(a.write(v,2,send)&&calls==3,"last array element changes");
    check(b.write(v,2,send)&&calls==4,"other program update is independent");
    check(a.write(v,1,send)&&calls==5,"changed count updates conservatively");
    check(a.write(v,2,send)&&calls==6,"array prefix never hides a subsequent full upload");
    v[0]=-0.f;check(a.write(v,2,send)&&calls==7,"signed zero is retained bitwise");
    std::uint32_t nan=0x7fc00042;std::memcpy(v,&nan,4);
    check(a.write(v,2,send)&&calls==8,"NaN payload is sent");
    check(!a.write(v,2,send)&&calls==8,"same NaN bits are reused");
    ++nan;std::memcpy(v,&nan,4);check(a.write(v,2,send)&&calls==9,"different NaN payload is sent");
    GpuUniformSnapshot retry;bool failed=false;
    try{retry.write(v,2,[]{throw std::runtime_error("synthetic send failure");});}catch(const std::runtime_error&){failed=true;}
    check(failed&&retry.write(v,2,send)&&calls==10,"failed writes do not publish a cache entry");
    check(!a.write(nullptr,0,send)&&calls==10,"zero count does not mutate state");
    for(unsigned count:{1u,257u}){failed=false;try{a.write(count==1?nullptr:v,count,send);}catch(const std::invalid_argument&){failed=true;}check(failed&&calls==10,"invalid payload fails without upload");}
    GpuUniformSnapshot recreated;check(recreated.write(v,2,send)&&calls==11,"new program generation has an empty snapshot");
    std::array<std::array<GpuParameterSnapshot<int>,4>,2> sampler;unsigned params=0;auto set=[&]{++params;};
    check(sampler[0][0].write(0,set)&&params==1,"first default-valued sampler write is required");
    check(!sampler[0][0].write(0,set)&&params==1,"unchanged sampler parameter is reused");
    check(sampler[1][0].write(0,set)&&params==2,"samplers with matching values remain independent");
    check(sampler[0][1].write(0,set)&&params==3,"different parameter slots remain independent");
    check(sampler[0][0].write(1,set)&&params==4,"filter/wrap update is sent");
    GpuParameterSnapshot<int> unit;check(unit.write(0,set)&&unit.write(1,set)&&!unit.write(1,set),"program sampler units track remapping");
    GpuParameterSnapshot<int> retry_param;failed=false;try{retry_param.write(4,[]{throw std::runtime_error("synthetic sampler failure");});}catch(const std::runtime_error&){failed=true;}
    check(failed&&retry_param.write(4,set),"failed sampler write remains dirty");
    std::printf("GPU uniform/parameter cache: PASS; %u checks\n",checks);return 0;
}catch(const std::exception& e){std::fprintf(stderr,"FAIL: %s (%u checks)\n",e.what(),checks);return 1;}}
