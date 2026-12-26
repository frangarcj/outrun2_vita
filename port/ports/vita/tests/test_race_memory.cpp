#include "platform/race_area.hpp"
#include <array>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
using M=outrun::platform::PcRaceMemory;
static unsigned checks{};
static void check(bool b,const char* s){++checks;if(!b)throw std::runtime_error(s);}
// Independent newest-overlap model; no cached pieces or sweep algorithm.
static const M::Region* reference(const M& m,std::uint32_t a,std::size_t n){
    const std::uint64_t lo=a,hi=lo+n;
    const auto& regions=m.regions();
    for(auto it=regions.rbegin();it!=regions.rend();++it){
        const std::uint64_t start=it->base,end=start+it->size;
        if(!n){if(lo>=start&&lo<=end)return &*it;continue;}
        if(!it->size||lo>=end||hi<=start)continue;
        return lo>=start&&hi<=end?&*it:nullptr;
    }
    return nullptr;
}
static void access(M& m,std::uint32_t a,std::size_t n,bool write){
    const auto* r=reference(m,a,n);check(m.mapped(a,n)==(r!=nullptr),"mapped disagrees with newest overlap model");
    try{auto* p=m.at(a,n,write);check(r&&(!write||r->writable),"forbidden access accepted");check(p==r->data+(a-r->base),"wrong owning region/pointer");}
    catch(const outrun::platform::PcRaceUnmapped&){check(!r,"mapped access reported unmapped");}
    catch(const std::logic_error&){check(r&&write&&!r->writable,"unexpected protection error");}
}
int main(){try{
    std::array<unsigned char,32768> bytes{};for(unsigned i=0;i<bytes.size();++i)bytes[i]=unsigned(i*73u+19u);
    M m;m.map(0x1000,bytes.data(),128);m.map_const(0x1020,bytes.data()+512,16);
    for(unsigned a=0xfff;a<=0x1081;++a)for(unsigned n=0;n<=33;++n){access(m,a,n,false);access(m,a,n,true);}
    m.clear();m.map(0xfffffff0u,bytes.data(),16);access(m,0xffffffffu,1,false);access(m,0xfffffffeu,4,false);access(m,0xfffffff0u,0,true);
    m.clear();m.map(0x1000,bytes.data(),128);access(m,0x1000,1,false);const auto mark=m.mark();
    for(unsigned k=0;k<12;++k){m.map_const(0x1010+k,bytes.data()+k*64,8);access(m,0x1010+k,2,false);}
    m.release(mark);access(m,0x1020,32,true);m.clear();access(m,0x1000,1,false);
    std::uint32_t rng=0x724193a5u;auto next=[&](){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;};
    for(unsigned iteration=0;iteration<5000;++iteration){
        if(iteration%37u==0)m.clear();
        if(iteration%11u==0&&!m.regions().empty())m.release(next()%(m.mark()+1));
        const unsigned base=0x1000+next()%4096u,n=next()%257u,offset=next()%30000u;
        if(next()&1u)m.map(base,bytes.data()+offset,n);else m.map_const(base,bytes.data()+offset,n);
        access(m,base,n,false);access(m,base,0,true);
        for(unsigned k=0;k<8;++k)access(m,0x0ff0+next()%4352u,next()%65u,(next()&1u)!=0);
    }
    // Owners clear and map the same lists again (the built table is reused):
    // exact replays, lists differing at one position, prefixes and extensions.
    std::array<std::array<M::Region,24>,3> lists{};
    for(auto& l:lists)for(auto& r:l)r={0x1000+next()%4096u,bytes.data()+next()%30000u,next()%257u,(next()&1u)!=0};
    for(unsigned iteration=0;iteration<3000;++iteration){
        auto l=lists[next()%3u];std::size_t count=l.size();
        switch(next()%4u){
            case 1:{auto& r=l[next()%l.size()];switch(next()%4u){case 0:++r.base;break;case 1:++r.data;break;case 2:++r.size;break;default:r.writable=!r.writable;}break;}
            case 2:count=next()%l.size();break;
            default:break;
        }
        m.clear();
        for(std::size_t i=0;i<count;++i)if(l[i].writable)m.map(l[i].base,l[i].data,l[i].size);else m.map_const(l[i].base,l[i].data,l[i].size);
        if(next()%4u==0)m.map(0x1000+next()%4096u,bytes.data()+next()%30000u,next()%257u);
        for(unsigned k=0;k<6;++k)access(m,0x0ff0+next()%4352u,next()%65u,(next()&1u)!=0);
        const auto mark=m.mark();
        for(unsigned k=next()%12u;k-->0;)m.map_const(0x1000+next()%4096u,bytes.data()+next()%30000u,next()%65u);
        for(unsigned k=0;k<4;++k)access(m,0x0ff0+next()%4352u,next()%65u,false);
        m.release(next()%2u?mark:next()%(mark+1));
        for(unsigned k=0;k<4;++k)access(m,0x0ff0+next()%4352u,next()%65u,(next()&1u)!=0);
    }
    // A call-site memory is cleared on entry and reused; a nested use gets its own.
    {outrun::platform::PcRaceMemoryScope::Site site;
        for(unsigned k=0;k<3;++k){
            outrun::platform::PcRaceMemoryScope outer(site);auto& a=*outer;
            check(&a==&site.memory&&a.regions().empty(),"site memory not reused cleared");
            a.map(0x1000,bytes.data()+k,64);access(a,0x1000+k,8,true);
            {outrun::platform::PcRaceMemoryScope inner(site);auto& b=*inner;
                check(&b!=&a&&b.regions().empty(),"nested site use shares the busy memory");
                b.map(0x2000,bytes.data(),16);access(b,0x2000,4,false);access(b,0x1000,4,false);}
            access(a,0x1000,4,false);access(a,0x2000,4,false);
        }
        check(!site.busy,"site left busy");}
    {   // Mirrors filled on first access: once per arming, for every way of reaching the bytes.
        struct Owner {M memory;std::array<unsigned char,64> mirror{};unsigned fills{};unsigned char value{1};} o;
        const auto fill=[](void* user){auto& owner=*static_cast<Owner*>(user);++owner.fills;owner.memory.lazy_done();owner.mirror.fill(owner.value);};
        auto arm=[&]{o.memory.clear();o.memory.map(0x1000,bytes.data(),256);
            o.memory.map(0x5000,o.mirror.data(),32);o.memory.lazy(fill,&o);
            o.memory.map(0x6000,o.mirror.data()+32,32);o.memory.lazy(fill,&o);};
        arm();check(o.memory.u8(0x1000)==bytes[0]&&o.fills==0,"an access elsewhere filled the mirror");
        check(o.memory.u8(0x5004)==1&&o.fills==1,"first mirror access did not fill once");
        check(o.memory.u8(0x6004)==1&&o.memory.u8(0x5008)==1&&o.fills==1,"one fill must serve both mirrors");
        o.value=2;arm();check(o.fills==1,"mapping filled the mirror");
        check(o.memory.mapped(0x6000,4)&&o.memory.u32(0x6000)==0x02020202u&&o.fills==2,"mapped() then the hot piece skipped the fill");
        check(o.memory.u8(0x6001)==2&&o.fills==2,"hot piece access filled again");
        o.value=3;o.memory.rearm_lazy();check(o.memory.u8(0x6001)==3&&o.fills==3,"rearmed mirror not refilled on the hot piece");
        o.value=4;arm();check(o.memory.u8(0x1000)==bytes[0],"table lookup");   // builds the table; the mirrors are part of it
        o.value=5;o.memory.rearm_lazy();
        {const auto mark=o.memory.mark();unsigned char local[8]{};o.memory.map(0x7000,local,8);   // overlay
         check(o.memory.u8(0x7000)==0&&o.fills==3,"overlay access filled the mirror");
         check(o.memory.bytes(0x5000,4).u8(0)==5&&o.fills==4,"bytes() view skipped the fill");
         o.memory.release(mark);}
        o.value=6;arm();o.memory.map(0x8000,o.mirror.data(),8);   // not lazy, mapped after the mirrors
        {const auto mark=o.memory.mark();unsigned char local[8]{};o.memory.map(0x7000,local,8);o.memory.lazy(fill,&o);
         o.memory.release(mark);}                                   // the released overlay's entry goes with it
        check(o.memory.u8(0x8000)==5&&o.fills==4,"a region mapped after the mirrors took their fill");
        check(o.memory.u8(0x5000)==6&&o.fills==5,"mirror not filled after an unrelated release");
    }
    m.clear();m.map(0x1000,bytes.data(),32);m.put32(0x1001,0x82f301a5u);check(m.u32(0x1001)==0x82f301a5u,"unaligned u32 round trip");
    m.put16(0x1007,0x3a6fu);check(m.u16(0x1007)==0x3a6fu,"unaligned u16 round trip");
    const std::uint32_t payloads[]{0,0x80000000u,0x7fc12345u,0x7f800000u,0xff800000u,0x3f812345u};
    for(auto bits:payloads){float v;std::memcpy(&v,&bits,4);m.putf(0x100b,v);float out=m.f32(0x100b);std::uint32_t result;std::memcpy(&result,&out,4);check(result==bits,"float payload bits changed");}
    std::printf("race-memory checks=%u passed\n",checks);return 0;
}catch(const std::exception& e){std::fprintf(stderr,"FAIL %s after %u checks\n",e.what(),checks);return 1;}}
