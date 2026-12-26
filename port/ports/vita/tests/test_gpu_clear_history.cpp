#include "gpu_clear_history.hpp"
#include <array>
#include <cstdio>
#include <limits>
#include <stdexcept>
using namespace outrun::vita;
namespace {
unsigned checks=0;
void check(bool value,const char* why){++checks;if(!value)throw std::runtime_error(why);}
std::uint32_t next(std::uint32_t& state){state^=state<<13;state^=state>>17;state^=state<<5;return state;}
}
int main(){try{
    using Key=GpuClearHistory::Key;
    GpuClearHistory history;
    const Key colour{1,7,0},alias{1,7,0},face{1,7,1},depth{2,7,0},other{1,8,0};
    check(!history.known(colour,0)&&history.size()==0,"unknown storage does not imply zero initialization");
    history.record(colour,0);
    check(history.known(alias,0)&&history.size()==1,"aliases share actual storage identity");
    check(!history.known(face,0)&&!history.known(depth,0)&&!history.known(other,0),"faces planes and resources are independent");
    history.record(face,17);history.record(depth,18);history.record(other,19);
    check(history.size()==4&&history.known(face,17)&&history.known(depth,18)&&history.known(other,19),"independent storage histories coexist");
    for(std::uint32_t word:{0u,0x80000000u,0x7fc00001u,0x7fc00002u,0xffffffffu}){
        history.record(colour,word);
        check(history.known(alias,word),"exact word including signed zero and NaN payload is retained");
        check(!history.known(alias,word^1u),"one changed word bit is not a known clear");
    }
    check(history.size()==4,"record updates preserve occupancy");
    history.invalidate(alias);
    check(!history.known(colour,0xffffffffu)&&history.known(face,17),"draw invalidation through alias affects only its storage");
    history.record(colour,0);
    history.invalidate_resource(1,7);
    check(history.size()==2&&!history.known(face,17)&&!history.known(colour,0),"source resource update invalidates every face");
    check(history.known(depth,18)&&history.known(other,19),"resource invalidation preserves distinct planes and resources");
    history.invalidate(Key{9,9,9});history.invalidate_resource(9,9);
    check(history.size()==2,"invalidating unknown identities is harmless");
    history.clear();check(history.size()==0&&!history.known(depth,18),"clear drops all knowledge");
    const Key max{std::numeric_limits<unsigned>::max(),std::numeric_limits<unsigned>::max(),std::numeric_limits<unsigned>::max()};
    history.record(max,9);history.record(Key{0,0,0},10);
    check(history.known(max,9)&&history.known(Key{0,0,0},10),"complete unsigned key domain is ordered without packed-key collisions");
    history.invalidate_resource(max.kind,max.id);
    check(history.size()==1&&history.known(Key{0,0,0},10),"resource invalidation handles maximum key without increment overflow");
    history.clear();
    for(unsigned i=0;i<GpuClearHistory::Capacity;++i){
        history.record(Key{1,i,0},i);
        check(history.size()<=GpuClearHistory::Capacity,"capacity is always bounded");
    }
    check(history.size()==GpuClearHistory::Capacity,"all capacity slots can be retained");
    history.record(Key{1,0,0},123);
    check(history.size()==GpuClearHistory::Capacity&&history.known(Key{1,0,0},123)&&history.known(Key{1,2047,0},2047),"updating existing key at capacity does not evict other histories");
    history.record(Key{3,88,2},99);
    check(history.size()==1&&history.known(Key{3,88,2},99)&&!history.known(Key{1,0,0},123),"new key at capacity conservatively drops old knowledge");

    // Independent image model: instructions operate on twelve 4x4 storage
    // planes, while aliases resolve to those same planes. Reference ALWAYS
    // clears; optimized skips only known exact full clears. Draw/source writes
    // invalidate before changing a pixel, and every read observes whole images.
    using Image=std::array<std::uint32_t,16>;
    std::array<Image,12> reference{},optimized{};
    std::array<Key,12> keys{};
    for(unsigned plane=0;plane<keys.size();++plane){
        keys[plane]=Key{1+plane/6,100+(plane%6)/3,plane%3};
        for(unsigned pixel=0;pixel<16;++pixel)reference[plane][pixel]=optimized[plane][pixel]=plane*97+pixel;
    }
    GpuClearHistory model_history;
    std::uint32_t random=0x181c0ff3;
    unsigned skipped=0,executed=0,draws=0,writes=0,reads=0;
    for(unsigned step=0;step<6000;++step){
        const unsigned plane=next(random)%keys.size(),operation=next(random)%8;
        const Key alias_key=keys[plane]; // API aliases deliberately converge.
        if(operation<4){
            const std::uint32_t word=(next(random)%4)*0x11111111u;
            reference[plane].fill(word);
            if(model_history.known(alias_key,word))++skipped;
            else{optimized[plane].fill(word);model_history.record(alias_key,word);++executed;}
        }else if(operation<6){
            model_history.invalidate(alias_key);
            const unsigned pixel=next(random)%16;const auto word=next(random);
            reference[plane][pixel]=optimized[plane][pixel]=word;++draws;
        }else if(operation==6){
            model_history.invalidate_resource(alias_key.kind,alias_key.id);
            const unsigned pixel=next(random)%16;const auto word=next(random);
            reference[plane][pixel]=optimized[plane][pixel]=word;++writes;
        }else ++reads;
        for(unsigned observed=0;observed<keys.size();++observed)
            check(reference[observed]==optimized[observed],"optimized clear/draw/write/read program matches independent full images");
        if(step%197==0)model_history.clear(); // Context reset loses knowledge.
    }
    check(skipped>50&&executed>1000&&draws>1000&&writes>500&&reads>500,"model exercised skipped and performed clears with real writes and observations");
    std::printf("GPU clear history: PASS; %u checks; model skipped=%u cleared=%u draws=%u writes=%u reads=%u\n",checks,skipped,executed,draws,writes,reads);return 0;
}catch(const std::exception& e){std::fprintf(stderr,"FAIL: %s (%u checks)\n",e.what(),checks);return 1;}}
