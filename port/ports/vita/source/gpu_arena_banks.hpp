#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace outrun::vita {
// Two non-overlapping banks inside the EXISTING 8 MiB allocation. Serial values
// are the pinned vitaGL query_fence timeline: submitted = query_fence.value,
// completed = *query_fence.address. The caller must own all submissions.
// reserve -> write -> GPU draw -> commit is one indivisible owner operation.
// Commit query_fence.value + 1 AFTER the draw: its scene_reset may end a scene.
// Wait is only for already submitted work. A caller may use its existing full
// glFinish fallback instead; then reset_after_finish with actual completion.
// This helper never submits, waits, allocates GPU memory or assumes frame delay.
class GpuArenaBanks {
public:
    static constexpr std::size_t ArenaBytes=8u*1024u*1024u;
    static constexpr std::size_t BankBytes=ArenaBytes/2;
    enum class Action { Ready,Wait,Finish };
    struct Plan {
        Action action;
        std::size_t offset{};
        unsigned bank_mask{};
        std::uint32_t wait_serial{};
    };
    // A logical frame is only a scheduling opportunity, never a fence. Rewind
    // only banks whose actual fragment completion covers their last use. This
    // avoids spending their small old tails and stamping both banks live again
    // before reserve() gets a chance to recycle either complete bank.
    // Return the mask of rewound banks; preserve every last-use serial.
    unsigned reclaim_completed(std::uint32_t submitted, std::uint32_t completed) {
        if (pending_) throw std::logic_error("GPU arena reclaim with uncommitted reservation");
        observe(submitted, completed);
        unsigned reclaimed = 0;
        for (unsigned bank = 0; bank < banks_.size(); ++bank) {
            if (banks_[bank].serial > completed) continue;
            banks_[bank].cursor = bank * BankBytes;
            if (!reclaimed) current_ = bank;
            reclaimed |= 1u << bank;
        }
        return reclaimed;
    }
    Plan reserve(std::size_t bytes,unsigned stride,std::uint32_t submitted,std::uint32_t completed){
        if(pending_)throw std::logic_error("GPU arena reservation already pending");
        if(!bytes||bytes>ArenaBytes||!stride||stride>65535||bytes%stride)
            throw std::invalid_argument("GPU arena byte/stride bounds");
        observe(submitted,completed);
        // Large draws remain supported through the original complete arena.
        // They occupy both banks conservatively until their completion serial.
        if(bytes>BankBytes){
            const auto serial=max_serial();
            if(serial>completed)return blocked(serial,submitted);
            banks_[0].cursor=BankBytes;banks_[1].cursor=ArenaBytes;
            current_=1;return ready(0,3,submitted);
        }
        for(unsigned turn=0;turn<2;++turn){
            const unsigned bank=(current_+turn)%2;
            std::size_t at=0;
            if(fits(bank,banks_[bank].cursor,bytes,stride,at)){
                banks_[bank].cursor=at+bytes;current_=bank;
                return ready(at,1u<<bank,submitted);
            }
        }
        // Appending never overwrites live bytes. Resetting a used bank does,
        // and is permitted only with a completed fragment notification.
        for(unsigned turn=1;turn<=2;++turn){
            const unsigned bank=(current_+turn)%2;
            std::size_t at=0;
            if(banks_[bank].serial<=completed&&fits(bank,bank*BankBytes,bytes,stride,at)){
                banks_[bank].cursor=at+bytes;current_=bank;
                return ready(at,1u<<bank,submitted);
            }
        }
        std::uint32_t earliest=0;
        for(unsigned bank=0;bank<2;++bank){
            std::size_t at=0;
            if(fits(bank,bank*BankBytes,bytes,stride,at)&&banks_[bank].serial<=submitted&&
               (!earliest||banks_[bank].serial<earliest))earliest=banks_[bank].serial;
        }
        if(earliest)return {Action::Wait,0,0,earliest};
        return {Action::Finish}; // Needed storage belongs to an unended scene.
    }
    void commit(std::uint32_t actual_draw_serial){
        if(!pending_)throw std::logic_error("GPU arena commit without reservation");
        if(!actual_draw_serial||actual_draw_serial<minimum_serial_||actual_draw_serial<last_committed_)
            throw std::logic_error("GPU arena invalid post-draw serial");
        for(unsigned bank=0;bank<2;++bank)if(pending_mask_&(1u<<bank))banks_[bank].serial=actual_draw_serial;
        last_committed_=actual_draw_serial;pending_=false;pending_mask_=0;
    }
    // Call only after the existing real glFinish succeeds. Its actual fragment
    // completion must cover every committed bank. Do not fabricate completion.
    void reset_after_finish(std::uint32_t completed){
        if(pending_)throw std::logic_error("GPU arena finish with uncommitted reservation");
        if(completed<max_serial()||completed<last_completed_)
            throw std::logic_error("GPU arena finish did not complete live storage");
        banks_={Bank{0,0},Bank{BankBytes,0}};current_=0;last_completed_=completed;
    }
private:
    struct Bank {std::size_t cursor;std::uint32_t serial;};
    std::array<Bank,2> banks_{{{0,0},{BankBytes,0}}};
    unsigned current_{},pending_mask_{};
    bool pending_{};
    std::uint32_t minimum_serial_{},last_committed_{},last_submitted_{},last_completed_{};
    std::uint32_t max_serial()const{return banks_[0].serial>banks_[1].serial?banks_[0].serial:banks_[1].serial;}
    static bool fits(unsigned bank,std::size_t cursor,std::size_t bytes,unsigned stride,std::size_t& at){
        const auto end=(bank+1)*BankBytes;
        const auto remainder=cursor%stride,padding=remainder?stride-remainder:0;
        if(cursor>end||padding>end-cursor)return false;
        at=cursor+padding;return bytes<=end-at;
    }
    void observe(std::uint32_t submitted,std::uint32_t completed){
        // The pinned library's 32-bit notification counter cannot be rebased
        // independently of its occlusion queries. Fail before future serial0;
        // resetting allocator cursors does NOT authorize resetting that timeline.
        if(submitted==std::numeric_limits<std::uint32_t>::max())
            throw std::overflow_error("GPU arena notification timeline exhausted");
        if(completed>submitted||submitted<last_submitted_||completed<last_completed_)
            throw std::logic_error("GPU arena notification timeline regressed");
        last_submitted_=submitted;last_completed_=completed;
    }
    Plan ready(std::size_t offset,unsigned mask,std::uint32_t submitted){
        pending_=true;pending_mask_=mask;minimum_serial_=submitted+1;
        return {Action::Ready,offset,mask,0};
    }
    static Plan blocked(std::uint32_t serial,std::uint32_t submitted){
        if(serial<=submitted)return {Action::Wait,0,0,serial};
        return {Action::Finish};
    }
};
}
