#include "runtime/frame_profile.hpp"
#include <cstdio>
#include <cstring>
#include <stdexcept>
namespace rt=outrun::runtime;
namespace pf=outrun::platform;
namespace {
unsigned checks{},reads{};
std::uint64_t tick(){return std::uint64_t(++reads)*10;}
void check(bool v,const char* why){++checks;if(!v)throw std::runtime_error(why);}
}
int main(){try{
    rt::profile_clock()={tick,1000000};rt::frame_profile()={};rt::frame_profile_window()={};
    const auto key=rt::profile_key(rt::ProfileEvent,17,0x123456);
    rt::profile_collection_enabled()=true;rt::frame_profile_live()=false;
    rt::frame_profile().frame_start(true);
    check(reads==2,"enabled main/window frame clocks");
    check(pf::pc_perf_enabled(),"enabled race collects named zones");
    {rt::ProfileScope scope(key);check(scope.sampled,"enabled scope samples");}
    check(reads==4,"enabled scope has two clock reads");
    check(rt::frame_profile().buckets.at(key).calls==1,"main bucket records one scope");
    check(rt::frame_profile().buckets.at(key).ticks==10,"main bucket duration");
    check(rt::frame_profile_window().buckets.at(key).ticks==10,"window bucket duration");
    rt::frame_wait_ticks()=0;const auto fence=rt::profile_key(rt::ProfileRenderer,0,rt::ProfPcFence);
    rt::frame_profile().add(fence,23);check(rt::frame_wait_ticks()==23,"enabled wait accounting");
    rt::profile_collection_enabled()=false;
    const auto before=reads;const auto main_calls=rt::frame_profile().buckets.at(key).calls;
    rt::frame_profile().add(key,999);rt::frame_profile().add_one(key,999);
    check(rt::frame_profile().buckets.at(key).calls==main_calls,"disabled direct accumulation stops");
    rt::frame_profile_live()=true;rt::hitch_frame().start=999;rt::hitch_frame().n=1;
    rt::frame_profile().frame_start(true);{rt::ProfileScope scope(key);check(!scope.sampled,"disabled scope does not sample");}
    check(reads==before,"disabled frame/live/scope read no profile clock");
    check(!rt::frame_profile().active&&!rt::frame_profile_window().active,"disabled frames are inactive");
    check(!rt::frame_profile().last_frame_start&&!rt::frame_profile_window().last_frame_start,"disabled frame timestamps cleared");
    check(!rt::hitch_frame().start&&!rt::hitch_frame().n,"disabled live hitch reset");
    check(!pf::pc_perf_enabled(),"disabled race stops named zone clocks");
    pf::PcPerfZone zone("policy test");{pf::PcPerfScope scope(zone);check(scope.z==nullptr,"disabled named scope has no sampled zone");}
    check(!zone.calls&&!zone.ticks,"disabled named scope stays empty");
    rt::frame_profile().add(fence,99);check(rt::frame_wait_ticks()==23,"disabled waits do not accumulate diagnostics");
    rt::FrameProfile local;local.active=true;local.last_frame_start=999;local.frame_start_one(true);
    check(!local.active&&!local.last_frame_start&&reads==before,"disabled helper reads no clock");
    auto* f=std::tmpfile();check(f!=nullptr,"temporary report file");rt::frame_profile_report(f);std::rewind(f);
    char text[256]{};const auto n=std::fread(text,1,sizeof(text)-1,f);std::fclose(f);
    check(n&&std::strstr(text,"collection disabled"),"disabled report is explicit");check(reads==before,"disabled report reads no clock");
    rt::profile_collection_enabled()=true;rt::frame_profile_live()=false;
    rt::frame_profile().frame_start(true);check(rt::frame_profile().frames==0,"reenable excludes disabled interval");
    check(pf::pc_perf_enabled(),"reenable restores named zones");
    {rt::ProfileScope scope(key);}
    check(rt::frame_profile().buckets.at(key).calls==2,"reenable restores bucket accounting");
    rt::frame_profile().frame_start(false);check(!pf::pc_perf_enabled(),"non-race disables named zones");
    std::printf("frame-profile policy checks=%u passed\n",checks);return 0;
}catch(const std::exception& e){std::fprintf(stderr,"FAIL %s after %u checks\n",e.what(),checks);return 1;}}
