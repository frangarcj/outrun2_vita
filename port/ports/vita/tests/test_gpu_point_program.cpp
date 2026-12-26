#include "gpu_point_program.hpp"
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>
using namespace outrun::vita;
namespace {
unsigned checks{};
void check(bool ok,const char* why){++checks;if(!ok)throw std::runtime_error(why);}
template<class F> void rejects(F f,const char* why){bool caught=false;try{f();}catch(const std::runtime_error&){caught=true;}check(caught,why);}
void put(std::array<std::uint32_t,256>& r,unsigned at,float f){std::memcpy(&r[at],&f,4);}
}
int main(){try{
    std::array<std::uint32_t,256> state{};
    put(state,154,.04767f);put(state,155,5);put(state,166,64);put(state,160,1);state[156]=state[157]=1;
    const auto cfg=gpu_point_config(state);
    check(cfg.size[0]==.04767f&&cfg.size[1]==5&&cfg.size[2]==64&&cfg.size[3]==1,"retail size state retains float bits");
    check(cfg.scale==std::array<float,4>{0,0,1,1},"retail attenuation and generated texture coordinates");
    state[156]=state[157]=0;const auto fixed=gpu_point_config(state);
    check(fixed.size[3]==0&&fixed.scale[3]==0,"fixed screen size and zero texture coordinates");
    const auto valid=state;
    for(unsigned at:{154u,155u,166u,158u,159u,160u}){
        state=valid;put(state,at,std::numeric_limits<float>::quiet_NaN());rejects([&]{gpu_point_config(state);},"non-finite render state rejected");
    }
    for(const auto [at,value]:{std::pair{154u,-1.f},{155u,-1.f},{166u,0.f},{166u,4.f},{166u,4097.f},{158u,-1.f},{159u,-1.f},{160u,-1.f}}){
        state=valid;put(state,at,value);rejects([&]{gpu_point_config(state);},"unsupported size/attenuation rejected");
    }
    // Padded records catch accidental reads from contiguous 16-byte vertices.
    struct Padded {float xyz[3];std::uint32_t colour,padding[2];};
    const Padded input[]{{{-0.f,2,3},0x80402010,{0xdeadbeef,0xfeedface}},{{4,5,-6},0xff987654,{1,2}}};
    const auto vertices=gpu_point_inputs(2,input,sizeof(Padded));
    check(vertices.size()==12,"each point expands to two triangles");
    constexpr float corners[6][2]{{0,0},{1,0},{0,1},{0,1},{1,0},{1,1}};
    for(unsigned i=0;i<12;++i){
        check(std::memcmp(&vertices[i],&input[i/6],16)==0,"XYZ and packed colour preserved bitwise");
        check(std::memcmp(vertices[i].corner,corners[i%6],8)==0,"static triangle corners");
    }
    check(sizeof(GpuPointInput)==24&&offsetof(GpuPointInput,colour)==12&&offsetof(GpuPointInput,corner)==16,"GPU stream ABI");
    check(gpu_point_inputs(0,nullptr,0).empty(),"zero count never dereferences input");
    rejects([&]{gpu_point_inputs(1,nullptr,16);},"missing points rejected");
    rejects([&]{gpu_point_inputs(1,input,15);},"short record rejected");
    rejects([&]{gpu_point_inputs(1,input,65536);},"oversized stride rejected");
    rejects([&]{gpu_point_inputs(10923,input,16);},"expanded index limit checked before input read");
    rejects([&]{gpu_point_inputs(129,input,65535);},"source byte bound checked before input read");
    rejects([&]{gpu_point_inputs(std::numeric_limits<unsigned>::max(),input,16);},"count multiplication cannot wrap");
    Padded bad=input[0];bad.xyz[1]=std::numeric_limits<float>::infinity();
    rejects([&]{gpu_point_inputs(1,&bad,sizeof bad);},"non-finite position rejected");
    std::printf("GPU point input/config: %u checks passed\n",checks);return 0;
}catch(const std::exception& e){std::fprintf(stderr,"FAIL: %s (%u checks)\n",e.what(),checks);return 1;}}
