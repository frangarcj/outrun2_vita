#include "gpu_index_range_cache.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
using namespace outrun::vita;
namespace {
unsigned checks=0;
void check(bool ok,const char* why){++checks;if(!ok)throw std::runtime_error(why);}
void range(GpuIndexRangeCache::Range actual,unsigned low,unsigned high,const char* why){
    check(actual.low==low&&actual.high==high,why);
}
template<class Exception,class F> void rejects(F&& f,const char* why){
    bool failed=false;try{f();}catch(const Exception&){failed=true;}
    check(failed,why);
}
}
int main(){try{
    GpuIndexRangeCache cache;
    std::array<std::uint16_t,7> values{12,0,65535,18,9,44,3};
    range(cache.get(1,0,values.data(),sizeof values,0,7),0,65535,"full extrema include 16-bit boundaries");
    check(cache.scanned_indices()==7&&cache.hits()==0&&cache.size()==1,"first request scans exactly its range");
    range(cache.get(1,0,values.data(),sizeof values,0,7),0,65535,"identical request reuses extrema");
    check(cache.scanned_indices()==7&&cache.hits()==1&&cache.size()==1,"hit does not rescan");
    range(cache.get(1,0,values.data(),sizeof values,3,3),9,44,"overlap selects only requested suffix");
    range(cache.get(1,0,values.data(),sizeof values,4,3),3,44,"different start is a separate range");
    range(cache.get(1,0,values.data(),sizeof values,3,1),18,18,"different count is a separate range");
    std::array<std::uint16_t,7> other{71,72,73,74,75,76,77};
    range(cache.get(2,0,other.data(),sizeof other,0,7),71,77,"two handles retain separate extrema");
    values[0]=6;values[1]=7;values[2]=8;
    range(cache.get(1,1,values.data(),sizeof values,0,3),6,8,"new generation at same address observes writes");
    range(cache.get(1,1,values.data(),sizeof values,0,7),3,44,"write generation selects full fresh data");
    range(cache.get(1,1,values.data(),sizeof(std::uint16_t)*3,0,3),6,8,"byte length participates in exact key");
    check(cache.size()==8,"distinct byte length publishes a separate entry");
    std::array<unsigned char,16> unaligned{};
    std::memcpy(unaligned.data()+1,other.data(),sizeof other);
    range(cache.get(3,0,unaligned.data()+1,sizeof other,1,5),72,76,"unaligned 16-bit input uses byte-safe reads");
    range(cache.get(3,0,unaligned.data()+1,sizeof other+1,6,1),77,77,"odd byte tail does not add an index");
    const auto size=cache.size();const auto hits=cache.hits(),scanned=cache.scanned_indices();
    rejects<std::invalid_argument>([&]{cache.get(0,0,values.data(),sizeof values,0,1);},"zero handle rejected");
    rejects<std::invalid_argument>([&]{cache.get(1,0,nullptr,sizeof values,0,7);},"null data rejected before existing cache hit");
    rejects<std::invalid_argument>([&]{cache.get(1,0,values.data(),sizeof values,0,0);},"zero count rejected");
    rejects<std::out_of_range>([&]{cache.get(1,0,values.data(),0,0,1);},"empty byte range rejected");
    rejects<std::out_of_range>([&]{cache.get(1,0,values.data(),1,0,1);},"partial index byte rejected");
    rejects<std::out_of_range>([&]{cache.get(1,0,values.data(),sizeof values,7,1);},"start at exclusive end rejected");
    rejects<std::out_of_range>([&]{cache.get(1,0,values.data(),sizeof values,8,1);},"start beyond end rejected");
    rejects<std::out_of_range>([&]{cache.get(1,0,values.data(),sizeof values,6,2);},"range extends beyond end rejected");
    rejects<std::out_of_range>([&]{cache.get(1,0,values.data(),sizeof values,std::numeric_limits<unsigned>::max(),2);},"start addition cannot wrap");
    rejects<std::out_of_range>([&]{cache.get(1,0,values.data(),sizeof values,1,std::numeric_limits<unsigned>::max());},"count addition cannot wrap");
    check(cache.size()==size&&cache.hits()==hits&&cache.scanned_indices()==scanned,"invalid requests never publish entries or statistics");
    cache.invalidate(1);
    check(cache.size()==3,"invalidation removes every generation/length/range of one handle");
    const auto before=cache.scanned_indices();
    range(cache.get(2,0,other.data(),sizeof other,0,7),71,77,"other handle survives invalidation");
    check(cache.scanned_indices()==before,"invalidation preserves other handle hit");
    cache.invalidate(0);cache.invalidate(99);
    check(cache.size()==3,"unknown handle invalidation is harmless");
    values.fill(1234);
    range(cache.get(1,0,values.data(),sizeof values,0,7),1234,1234,"released handle can be recreated after invalidation");
    std::array<std::uint16_t,16> windows{51,81,4,43,17,0,612,11,9,34,65535,12,19,22,33,2};
    for(unsigned first=0;first<windows.size();++first)for(unsigned count=1;count<=windows.size()-first;++count){
        const auto expected=std::minmax_element(windows.begin()+first,windows.begin()+first+count);
        range(cache.get(4,0,windows.data(),sizeof windows,first,count),*expected.first,*expected.second,"all overlapping windows agree with independent STL extrema");
        range(cache.get(4,0,windows.data(),sizeof windows,first,count),*expected.first,*expected.second,"all overlapping windows remain correct on a hit");
    }
    GpuIndexRangeCache bounded;
    const std::uint16_t one=17;
    for(unsigned i=1;i<=GpuIndexRangeCache::Capacity;++i){
        range(bounded.get(i,9,&one,sizeof one,0,1),17,17,"capacity population preserves each range");
        check(bounded.size()==i,"cache never exceeds published capacity");
    }
    range(bounded.get(1,9,&one,sizeof one,0,1),17,17,"hit at capacity does not evict");
    check(bounded.size()==GpuIndexRangeCache::Capacity&&bounded.hits()==1,"full cache hit preserves occupancy");
    range(bounded.get(4096,9,&one,sizeof one,0,1),17,17,"capacity miss clears and publishes fresh range");
    check(bounded.size()==1&&bounded.scanned_indices()==GpuIndexRangeCache::Capacity+1,"capacity miss stays bounded and scans once");
    range(bounded.get(1,9,&one,sizeof one,0,1),17,17,"evicted entry can be recomputed");
    check(bounded.size()==2&&bounded.hits()==1&&bounded.scanned_indices()==GpuIndexRangeCache::Capacity+2,"evicted key is a miss");
    bounded.invalidate(4096);check(bounded.size()==1,"invalidate after capacity clear removes only requested handle");
    std::printf("GPU index range cache: PASS; %u checks\n",checks);return 0;
}catch(const std::exception& e){std::fprintf(stderr,"FAIL: %s (%u checks)\n",e.what(),checks);return 1;}}
