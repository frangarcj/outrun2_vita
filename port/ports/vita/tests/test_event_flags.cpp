#include "platform/event_flag_snapshot.hpp"
#include <cstdio>

int main(){
    using namespace outrun::driving;
    PcEventControlState state;
    state.current_slot=0x12345678u;state.pause_depth=0xaabbccddu;
    for(std::size_t i=0;i<state.slots.size();++i)state.slots[i].flags=std::uint8_t((i*73u+19u)&255u);
    const auto flags=event_flag_snapshot(state);
    static_assert(flags.size()==410,"The guest event table contains exactly 410 flags");
    for(std::size_t i=0;i<flags.size();++i)if(flags[i]!=std::uint8_t((i*73u+19u)&255u))return 1;
    if(flags.front()!=19||flags.back()!=180)return 2;
    if(state.current_slot!=0x12345678u||state.pause_depth!=0xaabbccddu)return 3;
    std::puts("410 synthetic event flags preserved; adjacent host fields excluded");
}
