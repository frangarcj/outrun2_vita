#include "gpu_arena_banks.hpp"
#include <algorithm>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <vector>
using namespace outrun::vita;
namespace {
unsigned checks=0;
void check(bool value,const char* why){++checks;if(!value)throw std::runtime_error(why);}
template<class E,class F>void rejects(F&& f,const char* why){bool failed=false;try{f();}catch(const E&){failed=true;}check(failed,why);}
using Arena=GpuArenaBanks;using Action=Arena::Action;
std::uint32_t next(std::uint32_t& s){s^=s<<13;s^=s>>17;s^=s<<5;return s;}
}
int main(){try{
    Arena a;
    auto p=a.reserve(Arena::BankBytes,1,0,0);
    check(p.action==Action::Ready&&p.offset==0&&p.bank_mask==1,"first bank has complete capacity");a.commit(1);
    p=a.reserve(Arena::BankBytes,1,0,0);
    check(p.action==Action::Ready&&p.offset==Arena::BankBytes&&p.bank_mask==2,"second bank can append without waiting for first");a.commit(1);
    check(a.reserve(3,3,0,0).action==Action::Finish,"unended-scene storage requires existing finish fallback");
    p=a.reserve(3,3,1,0);
    check(p.action==Action::Wait&&p.wait_serial==1,"only ended scene serial can be waited for");
    p=a.reserve(3,3,1,1);
    check(p.action==Action::Ready&&p.offset%3==0,"completed bank is reusable with non-power-of-two alignment");a.commit(2);
    a.reset_after_finish(2);
    p=a.reserve(Arena::ArenaBytes,1,2,2);
    check(p.action==Action::Ready&&p.offset==0&&p.bank_mask==3,"draw exactly8MiB remains supported");a.commit(3);
    check(a.reserve(20,20,2,2).action==Action::Finish,"large draw protects both banks in active scene");
    p=a.reserve(20,20,3,2);check(p.action==Action::Wait&&p.wait_serial==3,"large draw protects both banks after submission");
    rejects<std::logic_error>([&]{a.reset_after_finish(2);},"pretended finish cannot release incomplete storage");
    a.reset_after_finish(3);
    p=a.reserve(Arena::BankBytes+20,1,3,3);check(p.action==Action::Ready&&p.offset==0&&p.bank_mask==3,"draw crossing bank boundary uses full existing arena");a.commit(4);
    a.reset_after_finish(4);
    // A draw can itself trigger vitaGL scene_reset. The serial AFTER the draw
    // may advance beyond the serial observed at reservation, and must be kept.
    p=a.reserve(Arena::BankBytes,1,4,4);check(p.action==Action::Ready,"reserve before draw-triggered scene reset");a.commit(7);
    p=a.reserve(Arena::BankBytes,1,6,4);check(p.action==Action::Ready,"other bank remains independently available");a.commit(7);
    check(a.reserve(1,1,6,6).action==Action::Finish,"post-draw serial7 cannot be mistaken for completed old scene");
    p=a.reserve(1,1,7,6);check(p.action==Action::Wait&&p.wait_serial==7,"post-draw scene7 wait becomes legal after EndScene");
    Arena independent;
    p=independent.reserve(Arena::BankBytes,1,0,0);independent.commit(1);
    p=independent.reserve(Arena::BankBytes,1,1,0);independent.commit(2);
    p=independent.reserve(20,20,1,1);
    check(p.action==Action::Ready&&p.offset==0,"one completed bank reuses without waiting for other active bank");independent.commit(2);
    p=independent.reserve(Arena::ArenaBytes,1,2,1);
    check(p.action==Action::Wait&&p.wait_serial==2,"whole-arena draw waits for both independent banks");
    Arena partial;
    p=partial.reserve(Arena::BankBytes,1,0,0);partial.commit(1);
    p=partial.reserve(Arena::BankBytes,1,1,0);partial.commit(2);
    p=partial.reserve(Arena::BankBytes,1,1,0);
    check(p.action==Action::Wait&&p.wait_serial==1,"partial wait selects ended bank while other bank belongs to active scene");
    const std::size_t still_live_begin=Arena::BankBytes,still_live_end=Arena::ArenaBytes;
    // Complete ONLY the requested notification. No scene submission, full
    // drain, cursor reset or completion of bank1 occurs on this path.
    p=partial.reserve(Arena::BankBytes,1,1,1);
    check(p.action==Action::Ready&&p.bank_mask==1&&p.offset==0&&
          (p.offset+Arena::BankBytes<=still_live_begin||p.offset>=still_live_end),
          "retry after partial completion reclaims only completed bank without overlapping live bank");
    partial.commit(2);
    rejects<std::logic_error>([&]{partial.reset_after_finish(1);},"partial notification cannot authorize full allocator reset");
    check(partial.reserve(1,1,1,1).action==Action::Finish,"other bank remains protected after partial-wait retry");
    Arena alignment;
    p=alignment.reserve(21,7,0,0);check(p.offset==0,"first non-power-of-two layout starts at zero");alignment.commit(1);
    p=alignment.reserve(30,10,0,0);check(p.action==Action::Ready&&p.offset==30,"layout switch aligns absolute cursor past live prefix");alignment.commit(1);
    a.reset_after_finish(7);
    p=a.reserve(65535u*64u,65535,7,7);check(p.action==Action::Ready&&p.offset==0,"near-bank-size high stride fits bank zero");a.commit(8);
    // This request cannot fit the alignment padding at bank1's beginning.
    p=a.reserve(65535u*64u,65535,7,7);check(p.action==Action::Finish,"alignment cannot silently cross a bank boundary");
    a.reset_after_finish(8);
    rejects<std::invalid_argument>([&]{a.reserve(0,1,8,8);},"empty allocation rejected");
    rejects<std::invalid_argument>([&]{a.reserve(Arena::ArenaBytes+1,1,8,8);},"oversized allocation rejected");
    rejects<std::invalid_argument>([&]{a.reserve(20,0,8,8);},"zero stride rejected");
    rejects<std::invalid_argument>([&]{a.reserve(20,65536,8,8);},"GXM stride bound rejected");
    rejects<std::invalid_argument>([&]{a.reserve(19,20,8,8);},"partial-vertex allocation rejected");
    rejects<std::logic_error>([&]{a.reserve(20,20,8,9);},"completion cannot exceed submission");
    rejects<std::logic_error>([&]{a.reserve(20,20,7,7);},"timeline regression rejected");
    p=a.reserve(20,20,8,8);
    rejects<std::logic_error>([&]{a.reserve(20,20,8,8);},"only one uncommitted allocation allowed");
    rejects<std::logic_error>([&]{a.reset_after_finish(8);},"finish cannot invent completion of an unsubmitted allocation");
    rejects<std::logic_error>([&]{a.commit(8);},"commit must identify future scene of actual draw");a.commit(9);
    rejects<std::logic_error>([&]{a.commit(9);},"duplicate commit rejected");
    Arena overflow;const auto last=std::numeric_limits<std::uint32_t>::max();
    p=overflow.reserve(1,1,last-1,last-1);check(p.action==Action::Ready,"last nonzero notification serial can still be committed");overflow.commit(last);
    overflow.reset_after_finish(last);
    rejects<std::overflow_error>([&]{overflow.reserve(1,1,last,last);},"32-bit serial wrap cannot silently authorize reuse");

    // Old completed tails can make two banks current-scene-live despite a new
    // scene requiring only3MiB. The control uses the old append-first policy.
    constexpr auto MiB = std::size_t(1024) * 1024;
    Arena old_tails, reclaimed_tails;
    for (auto* arena : {&old_tails, &reclaimed_tails}) {
        p = arena->reserve(3 * MiB, 16, 0, 0);
        check(p.action == Action::Ready && p.offset == 0, "tail fixture fills three quarters of bank zero");
        arena->commit(1);
        p = arena->reserve(3 * MiB, 16, 0, 0);
        check(p.action == Action::Ready && p.offset == Arena::BankBytes, "tail fixture fills three quarters of bank one");
        arena->commit(1);
    }
    for (unsigned draw = 0; draw < 2; ++draw) {
        p = old_tails.reserve(MiB, 16, 1, 1);
        check(p.action == Action::Ready, "old policy spends each completed bank tail");
        old_tails.commit(2);
    }
    check(old_tails.reserve(MiB, 16, 1, 1).action == Action::Finish,
          "old policy needs finish for third1MiB draw despite only3MiB of new scene data");
    check(reclaimed_tails.reclaim_completed(1, 1) == 3, "frame opportunity rewinds both actually completed banks");
    for (unsigned draw = 0; draw < 3; ++draw) {
        p = reclaimed_tails.reserve(MiB, 16, 1, 1);
        check(p.action == Action::Ready && p.bank_mask == 1 && p.offset == draw * MiB,
              "reclaimed policy packs three1MiB draws into one bank without finish");
        reclaimed_tails.commit(2);
    }
    check(reclaimed_tails.reclaim_completed(1, 1) == 2,
          "another logical begin cannot rewind bank containing current scene data");

    Arena frame_partial;
    p = frame_partial.reserve(Arena::BankBytes, 16, 0, 0); frame_partial.commit(1);
    p = frame_partial.reserve(MiB, 16, 1, 0); frame_partial.commit(2);
    check(frame_partial.reclaim_completed(1, 1) == 1, "partial completion reclaims only first bank");
    p = frame_partial.reserve(MiB, 16, 1, 1);
    check(p.action == Action::Ready && p.bank_mask == 1 && p.offset == 0,
          "reclaim prefers completed bank over current-scene bank tail");
    rejects<std::logic_error>([&] { frame_partial.reclaim_completed(1, 1); },
                              "logical begin cannot discard an uncommitted allocation");
    frame_partial.commit(2);
    check(frame_partial.reclaim_completed(1, 1) == 0, "logical frame label cannot complete either current-scene bank");
    p = frame_partial.reserve(3 * MiB, 16, 1, 1);
    check(p.action == Action::Ready && p.offset == MiB && p.bank_mask == 1,
          "current-scene prefix survives repeated begin without reset");
    frame_partial.commit(2);
    p = frame_partial.reserve(3 * MiB, 16, 1, 1);
    check(p.action == Action::Ready && p.offset == Arena::BankBytes + MiB && p.bank_mask == 2,
          "other current bank retains its original live prefix");
    frame_partial.commit(2);
    check(frame_partial.reserve(16, 16, 1, 1).action == Action::Finish,
          "both current banks still require real finish when full");

    Arena frame_large;
    p = frame_large.reserve(5 * MiB, 16, 0, 0); frame_large.commit(1);
    check(frame_large.reclaim_completed(1, 0) == 0, "submitted large draw protects both banks until actual completion");
    check(frame_large.reserve(16, 16, 1, 0).action == Action::Wait,
          "begin does not convert incomplete large draw into reusable storage");
    check(frame_large.reclaim_completed(1, 1) == 3, "large draw completion permits reclaim of both banks");
    p = frame_large.reserve(Arena::ArenaBytes, 16, 1, 1);
    check(p.action == Action::Ready && p.offset == 0 && p.bank_mask == 3,
          "exact8MiB draw remains available after completed-bank reclaim");
    frame_large.commit(2);
    check(frame_large.reclaim_completed(1, 1) == 0, "large current-scene draw remains live across logical begin");
    frame_large.reclaim_completed(2, 1);
    rejects<std::logic_error>([&] { frame_large.reclaim_completed(1, 1); }, "reclaim rejects submitted timeline regression");
    rejects<std::logic_error>([&] { frame_large.reclaim_completed(2, 0); }, "reclaim rejects completed timeline regression");
    rejects<std::logic_error>([&] { frame_large.reclaim_completed(2, 3); }, "reclaim rejects completion beyond submission");
    rejects<std::overflow_error>([&] { frame_large.reclaim_completed(last, last); }, "reclaim cannot rebase exhausted32bit timeline");

    // Independent outstanding-use model with arbitrary GPU lag. Each allocated
    // range remains live until its actual POST-draw fragment serial completes;
    // every Ready must be disjoint from every live submitted/unsubmitted use.
    struct Use {std::size_t begin,end;std::uint32_t serial;};
    Arena model;std::vector<Use> live;
    std::uint32_t random=0x182b4a73,submitted=0,completed=0;
    unsigned ready_count=0,wait_count=0,finish_count=0,scene_reset_draws=0,large_count=0;
    for(unsigned step=0;step<12000;++step){
        if(next(random)%5==0)++submitted; // explicit scene/frame boundary
        if(next(random)%7==0&&submitted>completed)completed+=next(random)%(submitted-completed+1);
        live.erase(std::remove_if(live.begin(),live.end(),[&](const Use& u){return u.serial<=completed;}),live.end());
        const unsigned stride=1+next(random)%255;
        std::size_t bytes=(1+next(random)%5000)*std::size_t(stride);
        if(step%53==0){bytes=(Arena::BankBytes/stride+1)*stride;++large_count;}
        auto plan=model.reserve(bytes,stride,submitted,completed);
        if(plan.action!=Action::Ready){
            if(plan.action==Action::Wait){
                ++wait_count;check(plan.wait_serial>completed&&plan.wait_serial<=submitted,"wait plan only names genuinely outstanding submitted work");
                // First integration uses full-finish fallback for Wait too.
            }else{++finish_count;}
            // Existing glFinish ends the active scene before waiting. All
            // previously committed uses must then have an ended serial.
            ++submitted;completed=submitted;live.clear();model.reset_after_finish(completed);
            plan=model.reserve(bytes,stride,submitted,completed);
        }
        check(plan.action==Action::Ready&&plan.offset%stride==0&&plan.offset<=Arena::ArenaBytes-bytes,"retry fits original allocation and stride");
        for(const auto& u:live)check(plan.offset+bytes<=u.begin||plan.offset>=u.end,"new CPU write never overlaps GPU-live bytes despite multi-frame lag");
        if(next(random)%6==0){++submitted;++scene_reset_draws;}
        const auto actual=submitted+1;model.commit(actual);live.push_back({plan.offset,plan.offset+bytes,actual});++ready_count;
    }
    check(ready_count==12000&&wait_count>100&&finish_count>10&&scene_reset_draws>1000&&large_count>100,"model exercises lag waits active-scene finish large draws and draw-triggered resets");
    // Main/START Devices own distinct arena storage but submit through one
    // context and ONE global notification timeline. Either Device's draw may
    // end the other's scene, and either one's fallback completes both arenas.
    struct SharedUse {unsigned owner;std::size_t begin,end;std::uint32_t serial;};
    std::array<Arena,2> devices;
    std::vector<SharedUse> shared_live;
    submitted=completed=0;random=0x18910ad3;
    std::array<unsigned,2> device_draws{};
    unsigned shared_waits=0,shared_finishes=0,shared_resets=0;
    for(unsigned step=0;step<10000;++step){
        const unsigned owner=step%2; // Alternate actual main/START ownership.
        if(next(random)%4==0)++submitted;
        if(next(random)%19==0&&submitted>completed+2)
            completed+=next(random)%(submitted-completed-1);
        shared_live.erase(std::remove_if(shared_live.begin(),shared_live.end(),[&](const SharedUse& use){return use.serial<=completed;}),shared_live.end());
        const unsigned stride=1+next(random)%255;
        const auto bytes=(1+next(random)%7000)*std::size_t(stride);
        auto plan=devices[owner].reserve(bytes,stride,submitted,completed);
        if(plan.action!=Action::Ready){
            if(plan.action==Action::Wait){
                ++shared_waits;check(plan.wait_serial>completed&&plan.wait_serial<=submitted,"interleaved Device only waits for globally submitted serial");
            }else ++shared_finishes;
            ++submitted;completed=submitted;shared_live.clear();
            // Only the Device invoking fallback resets its cursors. The other
            // observes shared completion on its next reserve without a reset.
            devices[owner].reset_after_finish(completed);
            plan=devices[owner].reserve(bytes,stride,submitted,completed);
        }
        check(plan.action==Action::Ready&&plan.offset%stride==0&&plan.offset<=Arena::ArenaBytes-bytes,"interleaved Device reservation stays within its owned arena");
        for(const auto& use:shared_live)if(use.owner==owner)
            check(plan.offset+bytes<=use.begin||plan.offset>=use.end,"interleaved Device never overwrites its live GPU ranges");
        // Switching Devices/targets can make this draw itself end a scene.
        if(next(random)%3!=0){++submitted;++shared_resets;}
        const auto serial=submitted+1;
        devices[owner].commit(serial);
        shared_live.push_back({owner,plan.offset,plan.offset+bytes,serial});++device_draws[owner];
    }
    check(device_draws[0]==5000&&device_draws[1]==5000&&shared_waits>50&&shared_resets>5000,"shared timeline model exercises both Devices lag and fallback with draw-triggered scene ends");
    // Independent partial-completion model: Wait advances only to its requested
    // ended serial. Other submitted/current-scene ranges stay live. In contrast
    // to the earlier fallback models, Wait NEVER resets allocator cursors.
    Arena wait_model;
    live.clear();submitted=completed=0;random=0x198a4b73;
    unsigned partial_waits=0,partial_with_live=0,partial_finishes=0;
    for(unsigned step=0;step<10000;++step){
        if(next(random)%3==0)++submitted;
        if(next(random)%17==0&&submitted>completed)
            completed+=next(random)%(submitted-completed+1);
        live.erase(std::remove_if(live.begin(),live.end(),[&](const Use& use){return use.serial<=completed;}),live.end());
        const unsigned stride=1+next(random)%255;
        const auto bytes=(1+next(random)%7000)*std::size_t(stride);
        auto plan=wait_model.reserve(bytes,stride,submitted,completed);
        if(plan.action==Action::Wait){
            ++partial_waits;
            check(plan.wait_serial>completed&&plan.wait_serial<=submitted,"partial wait never names current unended scene");
            completed=plan.wait_serial;
            live.erase(std::remove_if(live.begin(),live.end(),[&](const Use& use){return use.serial<=completed;}),live.end());
            if(!live.empty())++partial_with_live;
            plan=wait_model.reserve(bytes,stride,submitted,completed);
            check(plan.action==Action::Ready,"requested partial completion alone permits retry without reset");
        }else if(plan.action==Action::Finish){
            ++partial_finishes;++submitted;completed=submitted;live.clear();
            wait_model.reset_after_finish(completed);
            plan=wait_model.reserve(bytes,stride,submitted,completed);
        }
        check(plan.action==Action::Ready&&plan.offset%stride==0&&plan.offset<=Arena::ArenaBytes-bytes,"partial-wait model reservation preserves bounds and alignment");
        for(const auto& use:live)
            check(plan.offset+bytes<=use.begin||plan.offset>=use.end,"partial completion never releases another GPU-live range");
        if(next(random)%5==0)++submitted;
        const auto serial=submitted+1;
        wait_model.commit(serial);live.push_back({plan.offset,plan.offset+bytes,serial});
    }
    check(partial_waits>100&&partial_with_live>100&&partial_finishes>10,"partial-wait model exercises surviving live ranges and genuine full-drain fallback");
    // A separate overlap model observes real completion before reclaim. Logical
    // begins intentionally do not advance submitted/completed on their own.
    // A successful rewind is checked against surviving byte ranges, including
    // draws which themselves end a scene and GPU work delayed across frames.
    Arena frame_model;
    live.clear(); submitted = completed = 0; random = 0x209a4b73;
    unsigned logical_begins = 0, partial_reclaims = 0, no_reclaims = 0, frame_drains = 0;
    for (unsigned step = 0; step < 10000; ++step) {
        if (next(random) % 4 == 0) ++submitted;
        if (next(random) % 11 == 0 && submitted > completed)
            completed += next(random) % (submitted - completed + 1);
        live.erase(std::remove_if(live.begin(), live.end(), [&](const Use& use) {
            return use.serial <= completed;
        }), live.end());
        if (step % 7 == 0) {
            const auto mask = frame_model.reclaim_completed(submitted, completed);
            ++logical_begins;
            if (mask == 1 || mask == 2) ++partial_reclaims;
            if (!mask) ++no_reclaims;
        }
        const unsigned stride = 1 + next(random) % 255;
        auto bytes = (1 + next(random) % 7000) * std::size_t(stride);
        if (step % 97 == 0) bytes = (Arena::BankBytes / stride + 1) * stride;
        auto plan = frame_model.reserve(bytes, stride, submitted, completed);
        if (plan.action != Action::Ready) {
            ++frame_drains; ++submitted; completed = submitted; live.clear();
            frame_model.reset_after_finish(completed);
            plan = frame_model.reserve(bytes, stride, submitted, completed);
        }
        check(plan.action == Action::Ready && plan.offset % stride == 0 &&
              plan.offset <= Arena::ArenaBytes - bytes, "frame reclaim model preserves byte bounds and alignment");
        for (const auto& use : live)
            check(plan.offset + bytes <= use.begin || plan.offset >= use.end,
                  "frame reclaim never overwrites any independently tracked live range");
        if (next(random) % 5 == 0) ++submitted;
        const auto serial = submitted + 1;
        frame_model.commit(serial); live.push_back({plan.offset, plan.offset + bytes, serial});
    }
    check(logical_begins > 1000 && partial_reclaims > 10 && no_reclaims > 10 && frame_drains > 10,
          "frame model exercises partial completion current-scene retention GPU lag and required drains");
    std::printf("Frame reclaim model: begins=%u partial=%u none=%u drains=%u\n",
                logical_begins, partial_reclaims, no_reclaims, frame_drains);
    std::printf("GPU arena banks: PASS; %u checks; allocations=%u waitPlans=%u finishPlans=%u drawSceneResets=%u large=%u; sharedDeviceDraws=%u/%u sharedWaits=%u sharedFinishes=%u sharedSceneResets=%u; partialWaits=%u partialWaitsWithLive=%u partialFinishes=%u\n",checks,ready_count,wait_count,finish_count,scene_reset_draws,large_count,device_draws[0],device_draws[1],shared_waits,shared_finishes,shared_resets,partial_waits,partial_with_live,partial_finishes);return 0;
}catch(const std::exception& e){std::fprintf(stderr,"FAIL: %s (%u checks)\n",e.what(),checks);return 1;}}
