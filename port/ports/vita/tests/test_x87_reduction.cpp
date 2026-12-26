// White-box regression: compile the production ARM32 branch in this TU and
// compare its reduction with the original native-128-bit algorithm on the host.
#define OR2_X87_FAST 1
#define OR2_FORCE_PORTABLE_WIDE 1
#include "driving/pc_x87.cpp"
#include <cstdio>
#include <initializer_list>

#if !defined(__SIZEOF_INT128__)
#error This independent reference test requires a host with unsigned __int128
#endif
namespace {
using Wide=unsigned __int128;
bool reference(double x,unsigned& quadrant,double& rh,double& rl) {
    const Wide pi=(Wide(3)<<64)|0x243F6A8885A308D3ull;
    int e=0;const double m=std::frexp(std::fabs(x),&e);
    const Wide mantissa=Wide(std::uint64_t(std::ldexp(m,53)));
    int shift=e-53+65;
    if(shift<0)return false;
    Wide remainder=mantissa%pi;
    unsigned q=unsigned(mantissa/pi)&3u;
    for(;shift>0;--shift) {
        remainder<<=1;q=(q<<1)&3u;
        if(remainder>=pi) {remainder-=pi;q=(q+1u)&3u;}
    }
    double sign=1.0;
    if(remainder>(pi>>1)) {remainder=pi-remainder;q=(q+1u)&3u;sign=-1.0;}
    const double hi=double(std::uint64_t(remainder>>13))*8192.0;
    const double lo=double(std::uint64_t(remainder&0x1fffu));
    rh=sign*std::ldexp(hi,-65);rl=sign*std::ldexp(lo,-65);
    if(x<0) {rh=-rh;rl=-rl;q=(4u-q)&3u;}
    quadrant=q;return true;
}
bool same_bits(double a,double b) {
    std::uint64_t x=0,y=0;std::memcpy(&x,&a,8);std::memcpy(&y,&b,8);return x==y;
}
unsigned cases=0;
bool verify(double x) {
    ++cases;
    unsigned q=99,refq=99;double hi=7,lo=9,refhi=7,reflo=9;
    const bool got=outrun::driving::x87_reduce_large(x,q,hi,lo);
    const bool want=reference(x,refq,refhi,reflo);
    if(got!=want || q!=refq || !same_bits(hi,refhi) || !same_bits(lo,reflo)) {
        std::fprintf(stderr,"Reduction mismatch x=%a q=%u/%u hi=%a/%a lo=%a/%a\n",x,q,refq,hi,refhi,lo,reflo);
        return false;
    }
    if(std::fabs(x)>=256.0 && std::fabs(x)<0x1p63) {
        const double s=std::sin(refhi)+std::cos(refhi)*reflo;
        const double c=std::cos(refhi)-std::sin(refhi)*reflo;
        const double quadrants[]{s,c,-s,-c};
        using namespace outrun::driving;
        if(!same_bits(x87_sin(X87(x)).v,quadrants[refq]) ||
           !same_bits(x87_cos(X87(x)).v,quadrants[(refq+1)&3u])) {
            std::fprintf(stderr,"Trigonometry mismatch x=%a\n",x);return false;
        }
    }
    return true;
}
}
int main() {
    if(!verify(0.0)||!verify(-0.0))return 1;
    for(int exponent=-32;exponent<=62;++exponent) {
        const auto x=std::ldexp(1.0,exponent);
        for(double value:{x,std::nextafter(x,0.0),std::nextafter(x,std::numeric_limits<double>::infinity())})
            if(!verify(value)||!verify(-value))return 1;
    }
    std::uint64_t rng=0x1C34B987E57D9201ull;
    for(unsigned i=0;i<100000;++i) {
        rng=rng*6364136223846793005ull+1442695040888963407ull;
        const auto exponent=std::uint64_t(1023-32+i%95);
        const auto bits=(rng&(1ull<<63))|(exponent<<52)|(rng&0xfffffffffffffull);
        double value=0;std::memcpy(&value,&bits,8);
        if(!verify(value))return 1;
    }
    std::printf("Portable x87 reduction: PASS; %u inputs, exact agreement with upstream unsigned __int128 reference\n",cases);
    return 0;
}
