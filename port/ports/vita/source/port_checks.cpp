#include "port_checks.hpp"
#include "input.hpp"
#include "driving/pc_x87.hpp"
#include "recomp/x86rt.hpp"
#include <array>
#include <limits>
#include <stdexcept>

namespace outrun::vita {
namespace {
struct FixtureMemory {
    std::array<std::uint8_t,64> bytes{};
    static std::uint8_t* at(void* user,std::uint32_t address,std::uint32_t count,bool) {
        auto& memory=*static_cast<FixtureMemory*>(user);
        constexpr std::uint32_t base=0x12340000u;
        if(address<base || std::uint64_t(address-base)+count>memory.bytes.size())
            throw std::out_of_range("fixture guest address");
        return memory.bytes.data()+(address-base);
    }
};
}
CheckResult run_port_checks(std::FILE* log) {
    CheckResult result{};
    auto check=[&](bool ok,const char* message) {
        ++result.checks;
        if(!ok) {
            ++result.failures;
            if(log) std::fprintf(log,"FAIL: %s\n",message);
        }
    };
    using namespace runtime;
    static constexpr std::uint32_t hw[]{Cross,Circle,Square,Triangle,L,R,Start,Select,Left,Up,Right,Down};
    static constexpr std::uint64_t game[]{PadA,PadB,PadX,PadY,PadL,PadR,PadPlus,PadMinus,PadLeft,PadUp,PadRight,PadDown};
    // All physical button combinations, not just isolated press cases.
    for(unsigned mask=0;mask<(1u<<12);++mask) {
        Sample sample{true};
        std::uint64_t expected=0;
        for(unsigned bit=0;bit<12;++bit) if(mask&(1u<<bit)) {
            sample.buttons|=hw[bit]; expected|=game[bit];
        }
        PadMapper mapper;
        auto p=mapper.update(sample);
        check(p.connected && p.held==expected && p.down==expected && p.up==0,"initial button mapping");
        p=mapper.update(sample);
        check(p.held==expected && p.down==0 && p.up==0,"held buttons do not repeat edges");
        p=mapper.update({});
        check(!p.connected && p.held==0 && p.up==expected && p.down==0,"disconnect releases held buttons");
        p=mapper.unchanged();
        check(p.up==0 && p.down==0 && !p.connected,"no-sample state does not repeat release");
    }
    check(axis(0)==-32768 && axis(128)==0 && axis(255)==32767,"horizontal endpoints and center");
    check(axis(0,true)==32767 && axis(128,true)==0 && axis(255,true)==-32768,"vertical endpoints and center");
    for(unsigned v=0;v<256;++v) {
        const auto value=static_cast<std::uint8_t>(v);
        PadMapper mapper;
        const auto p=mapper.update({true,0,value,value,value,value});
        check(p.left.x==axis(value) && p.right.x==axis(value),"both horizontal sticks mapped");
        check(p.left.y==axis(value,true) && p.right.y==axis(value,true),"both vertical sticks inverted");
        check(p.left.x>=-32768 && p.left.x<=32767 && p.left.y>=-32768 && p.left.y<=32767,"axis range");
        const int delta=static_cast<int>(v)-128;
        const bool in_deadzone=(delta>=-AnalogDeadzone && delta<=AnalogDeadzone);
        if(in_deadzone) check(axis(value)==0 && axis(value,true)==0,"deadzone neutralizes stick drift");
        else check(axis(value)!=0 && axis(value,true)!=0,"outside deadzone produces non-zero steering");
        if(v) {
            const int prev_delta=static_cast<int>(v-1)-128;
            const bool prev_dead=(prev_delta>=-AnalogDeadzone && prev_delta<=AnalogDeadzone);
            if(in_deadzone && prev_dead)
                check(axis(value)==0 && axis(value,true)==0,"deadzone flat zero");
            else
                check(axis(value)>axis(static_cast<std::uint8_t>(v-1)) &&
                      axis(value,true)<axis(static_cast<std::uint8_t>(v-1),true),"monotonic axes outside deadzone");
        }
    }
    PadMapper mapper;
    auto p=mapper.update({true,Cross|L,0,255,255,0});
    p=mapper.unchanged();
    check(p.held==(PadA|PadL) && p.down==0 && p.up==0 && p.left.x==-32768,"no sample retains state without edges");
    p=mapper.update({true,Circle|L});
    check(p.held==(PadB|PadL) && p.down==PadB && p.up==PadA,"simultaneous press/release");
    p=mapper.update({true,0x80000000u});
    check(p.held==0,"unmapped hardware bits ignored");
    mapper.update({true,Cross,0,0,0,0});
    p=mapper.update({false,Cross,0,0,0,0});
    check(!p.connected && p.held==0 && p.left.x==0 && p.left.y==0 && p.right.x==0 && p.right.y==0,"failure neutralizes axes");
    p=mapper.update({true,Cross});
    check(p.down==PadA && p.up==0,"reconnection produces a fresh press");

    using namespace driving;
    check(x87_set_control(0x007f),"upstream Single24 precision accepted");
    check(!x87_set_control(0x027f),"unsupported Double53 precision rejected");
    check(x87_set_control(0x007f),"restore Single24 precision");
    check(x87_add(16777216.0,1.0)==16777216.0,"Single24 rounds a tie to even");
    check(x87_add(16777216.0,3.0)==16777220.0,"Single24 rounds an odd tie upward");
    check(x87_sub(3.5,1.25)==2.25 && x87_mul(1.5,2.0)==3.0,"upstream x87 arithmetic");
    check(x87_div(7.0,2.0)==3.5 && x87_sqrt_op(4.0)==2.0,"upstream x87 division/sqrt");
    check(x87_ftol32(X87(-3.75))==-3,"upstream truncation toward zero");
    check(x87_ftol32(X87(std::numeric_limits<double>::quiet_NaN()))==std::numeric_limits<std::int32_t>::min(),"upstream invalid conversion");

    std::uint32_t rng=0xA6B81234u;
    for(unsigned i=0;i<1024;++i) {
        rng=rng*1664525u+1013904223u; const auto a=rng;
        rng=rng*1664525u+1013904223u; const auto b=rng;
        const auto wide=std::uint64_t(a)+b;
        const auto signed_wide=std::int64_t(std::int32_t(a))+std::int64_t(std::int32_t(b));
        or2x86::Fl flags{};
        const auto sum=or2x86::add<32>(flags,a,b);
        check(sum==std::uint32_t(wide) && flags.cf==(wide>0xffffffffull) && flags.zf==(sum==0),"r4dius integer result/carry/zero");
        check(flags.of==(signed_wide>2147483647ll || signed_wide<(-2147483647ll-1)),"r4dius integer overflow");
    }
    FixtureMemory memory;
    or2x86::Cpu cpu{};
    cpu.mem_user=&memory;
    cpu.mem_at=&FixtureMemory::at;
    constexpr auto base=0x12340000u;
    or2x86::st32(cpu,base+1,0xAABBCCDDu);
    check(or2x86::ld32(cpu,base+1)==0xAABBCCDDu && memory.bytes[1]==0xDD && memory.bytes[4]==0xAA,"unaligned upstream mapped-memory access");
    const auto before=memory.bytes;
    bool rejected=false;
    try { or2x86::st32(cpu,base+62,1); } catch(const std::out_of_range&) { rejected=true; }
    check(rejected && before==memory.bytes,"callback fault prevents partial store");
    if(log) std::fprintf(log,"r4dius/Vita portability: %s; checks=%u failures=%u\n",
                         result.failures?"FAIL":"PASS",result.checks,result.failures);
    return result;
}
}
